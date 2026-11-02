/*
 * Copyright 2026, UNSW
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <microkit.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <libvmm/guest_ram.h>
#include <libvmm/pci.h>
#include <libvmm/virtio/virtq.h>
#include <libvmm/virtio/virtio.h>
#include <libvmm/virtio/iterator.h>

/* These are incorrect if VIRTIO_F_EVENT_IDX feature is negotitated, but we don't support that for now. */
static inline size_t virtio_desc_ring_size_bytes(struct virtq *virtq)
{
    return virtq->num * sizeof(struct virtq_desc);
}

static inline size_t virtio_avail_ring_size_bytes(struct virtq *virtq)
{
    /* There are 2 u16 before the actual ring. */
    return 4 + virtq->num * sizeof(uint16_t);
}

static inline size_t virtio_used_ring_size_bytes(struct virtq *virtq)
{
    /* There are 2 u16 before the actual ring. */
    return 4 + virtq->num * sizeof(struct virtq_used_elem);
}

struct virtq_desc *virtio_get_desc_ring(struct virtq *virtq)
{
    uint64_t desc_ring_gpa = (uint64_t)virtq->desc_gpa;
    return (struct virtq_desc *)gpa_to_hva(desc_ring_gpa, virtio_desc_ring_size_bytes(virtq));
}

struct virtq_avail *virtio_get_avail_ring(struct virtq *virtq)
{
    uint64_t avail_ring_gpa = (uint64_t)virtq->avail_gpa;
    return (struct virtq_avail *)gpa_to_hva(avail_ring_gpa, virtio_avail_ring_size_bytes(virtq));
}

struct virtq_used *virtio_get_used_ring(struct virtq *virtq)
{
    uint64_t used_ring_gpa = (uint64_t)virtq->used_gpa;
    return (struct virtq_used *)gpa_to_hva(used_ring_gpa, virtio_used_ring_size_bytes(virtq));
}

bool virtio_virtq_set_size(virtio_device_t *dev, uint32_t size)
{
    struct virtq *virtq = get_current_virtq_by_handler(dev);
    if (!virtq) {
        return false;
    }
    if (dev->vqs[dev->regs.queue_sel].ready || !size || size > VIRTIO_DEFAULT_QUEUE_SIZE
        || (size & (size - 1))) {
        LOG_VMM_ERR("invalid queue size %u or queue is already ready\n", size);
        return false;
    }
    virtq->num = size;
    return true;
}

bool virtio_virtq_set_ready(virtio_device_t *dev, uint32_t ready)
{
    struct virtq *virtq = get_current_virtq_by_handler(dev);
    if (!virtq || ready > 1 || (ready && !virtq->num)) {
        return false;
    }
    dev->vqs[dev->regs.queue_sel].ready = ready;
    return true;
}

bool virtio_virtq_notify(virtio_device_t *dev, uint32_t queue)
{
    if (queue >= dev->num_vqs || !dev->vqs[queue].ready) {
        LOG_VMM_ERR("notification for unavailable queue %u\n", queue);
        return false;
    }
    dev->regs.queue_notify = queue;
    /* Device callbacks currently select the notified queue through queue_sel. */
    uint32_t queue_sel = dev->regs.queue_sel;
    dev->regs.queue_sel = queue;
    bool success = dev->funs->queue_notify(dev);
    dev->regs.queue_sel = queue_sel;
    return success;
}

uint64_t virtio_desc_chain_payload_len(virtio_queue_handler_t *vq_handler, uint16_t desc_head)
{
    if (!(vq_handler->ready)) {
        LOG_VMM_ERR("vq is not ready!\n");
        return 0;
    }

    uint64_t payload_len = 0;
    uint64_t unused, desc_len;
    virtio_desc_chain_iterator_t iter;
    if (!virtio_desc_chain_iterator_new(vq_handler, desc_head, &iter)) {
        LOG_VMM_ERR("failed to create iterator\n");
        return 0;
    }

    while (true) {
        virtio_desc_chain_iterator_status_t status = virtio_desc_chain_iterator_next(&iter, &unused, &desc_len);
        if (status == VIRTIO_ITERATOR_ERROR) {
            return 0;
        } else if (status == VIRTIO_ITERATOR_MOVED) {
            payload_len += desc_len;
        } else if (status == VIRTIO_ITERATOR_EXHAUSTED) {
            return payload_len;
        }
    }
}

bool virtio_read_data_from_desc_chain(virtio_queue_handler_t *vq_handler, uint16_t desc_head, uint64_t bytes_to_read,
                                      uint64_t read_off, char *data)
{
    if (!(vq_handler->ready)) {
        LOG_VMM_ERR("vq is not ready!\n");
        return false;
    }

    if (bytes_to_read > UINT64_MAX - read_off) {
        return false;
    }
    virtio_desc_chain_iterator_t iter;
    if (!virtio_desc_chain_iterator_new(vq_handler, desc_head, &iter)) {
        LOG_VMM_ERR("failed to create iterator\n");
        return 0;
    }

    uint64_t current_list_byte = read_off;
    uint64_t end_list_byte = read_off + bytes_to_read;
    uint64_t current_desc_start_byte = 0;
    while (true) {
        uint64_t desc_gpa, desc_len;
        virtio_desc_chain_iterator_status_t status = virtio_desc_chain_iterator_next(&iter, &desc_gpa, &desc_len);
        if (status == VIRTIO_ITERATOR_ERROR) {
            return false;
        } else if (status == VIRTIO_ITERATOR_MOVED) {
            uint64_t current_desc_end_byte = current_desc_start_byte + desc_len;

            if (current_list_byte >= current_desc_start_byte && current_list_byte < current_desc_end_byte) {
                /* This descriptor have what we need, copy it over to `data`. */
                uint64_t copy_size = MIN(current_desc_end_byte, end_list_byte) - current_list_byte;
                uint64_t offset = current_list_byte - current_desc_start_byte;
                if (offset > UINT64_MAX - desc_gpa) {
                    return false;
                }
                uint64_t src_gpa = desc_gpa + offset;
                void *src_hva = gpa_to_hva(src_gpa, copy_size);
                if (!src_hva) {
                    return false;
                }
                char *dest = data + (current_list_byte - read_off);

                memcpy(dest, src_hva, copy_size);
                current_list_byte += copy_size;
            }

            current_desc_start_byte += desc_len;

            assert(current_list_byte <= end_list_byte);
            if (current_list_byte == end_list_byte) {
                return true;
            }
        } else if (status == VIRTIO_ITERATOR_EXHAUSTED) {
            return current_list_byte == end_list_byte;
        }
    }
}

bool virtio_write_data_to_desc_chain(virtio_queue_handler_t *vq_handler, uint16_t desc_head, uint64_t bytes_to_write,
                                     uint64_t write_off, char *data)
{
    if (!(vq_handler->ready)) {
        LOG_VMM_ERR("vq is not ready!\n");
        return false;
    }

    if (bytes_to_write > UINT64_MAX - write_off) {
        return false;
    }
    virtio_desc_chain_iterator_t iter;
    if (!virtio_desc_chain_iterator_new(vq_handler, desc_head, &iter)) {
        LOG_VMM_ERR("failed to create iterator\n");
        return 0;
    }

    uint64_t current_list_byte = write_off;
    uint64_t end_list_byte = write_off + bytes_to_write;
    uint64_t current_desc_start_byte = 0;
    while (true) {
        uint64_t desc_gpa, desc_len;
        virtio_desc_chain_iterator_status_t status = virtio_desc_chain_iterator_next(&iter, &desc_gpa, &desc_len);
        if (status == VIRTIO_ITERATOR_ERROR) {
            return false;
        } else if (status == VIRTIO_ITERATOR_MOVED) {
            uint64_t current_desc_end_byte = current_desc_start_byte + desc_len;

            if (current_list_byte >= current_desc_start_byte && current_list_byte < current_desc_end_byte) {
                /* This descriptor have what we need, copy `data` to guest RAM. */
                uint64_t copy_size = MIN(current_desc_end_byte, end_list_byte) - current_list_byte;
                char *src = data + (current_list_byte - write_off);
                uint64_t offset = current_list_byte - current_desc_start_byte;
                if (offset > UINT64_MAX - desc_gpa) {
                    return false;
                }
                uint64_t dest_gpa = desc_gpa + offset;
                void *dest_hva = gpa_to_hva(dest_gpa, copy_size);
                if (!dest_hva) {
                    return false;
                }

                memcpy(dest_hva, src, copy_size);
                current_list_byte += copy_size;
            }

            current_desc_start_byte += desc_len;

            assert(current_list_byte <= end_list_byte);
            if (current_list_byte == end_list_byte) {
                return true;
            }
        } else if (status == VIRTIO_ITERATOR_EXHAUSTED) {
            return current_list_byte == end_list_byte;
        }
    }
}

bool virtio_virtq_peek_avail(virtio_queue_handler_t *vq_handler, uint16_t *ret)
{
    if (!(vq_handler->ready)) {
        LOG_VMM_ERR("vq is not ready!\n");
        return false;
    }

    struct virtq *virtq = &vq_handler->virtq;
    struct virtq_avail *avail_ring = virtio_get_avail_ring(virtq);
    if (!avail_ring) {
        LOG_VMM_ERR("invalid available ring GPA\n");
        return false;
    }

    if ((uint16_t)(avail_ring->idx - vq_handler->last_idx) > virtq->num) {
        LOG_VMM_ERR("available ring advanced beyond queue capacity\n");
        return false;
    }

    if (vq_handler->last_idx != avail_ring->idx) {
        *ret = avail_ring->ring[vq_handler->last_idx % virtq->num];
        return true;
    }

    return false;
}

bool virtio_virtq_pop_avail(virtio_queue_handler_t *vq_handler, uint16_t *ret)
{
    uint16_t desc_head;
    bool available = virtio_virtq_peek_avail(vq_handler, &desc_head);

    if (available) {
        *ret = desc_head;
        vq_handler->last_idx++;
    }

    return available;
}

void virtio_virtq_add_used(virtio_queue_handler_t *vq_handler, uint16_t desc_head, uint32_t len)
{
    if (!(vq_handler->ready)) {
        LOG_VMM_ERR("vq is not ready!\n");
        return;
    }

    struct virtq *virtq = &vq_handler->virtq;
    struct virtq_used *used_ring = virtio_get_used_ring(virtq);
    if (!used_ring) {
        LOG_VMM_ERR("invalid used ring GPA\n");
        return;
    }

    struct virtq_used_elem *used_elem = &used_ring->ring[used_ring->idx % virtq->num];
    used_elem->id = desc_head;
    used_elem->len = len;
    used_ring->idx++;
}

void virtio_set_interrupt_status(struct virtio_device *dev, bool used_buffer, bool config_change)
{
    /* Set the reason of the irq.
       bit 0: used buffer
       bit 1: configuration change */
    dev->regs.interrupt_status = 0;
    if (used_buffer) {
        dev->regs.interrupt_status |= 0x1;
    }
    if (config_change) {
        dev->regs.interrupt_status |= 0x2;
    }

    if (dev->transport_type == VIRTIO_TRANSPORT_PCI) {
        /*
         * virtIO spec 4.1.4.5.1 Device Requirements: ISR status capability
         */
        if (!pci_device_set_irq_status(dev->transport.pci.pci_handle, dev->regs.interrupt_status != 0)) {
            LOG_VMM_ERR("failed to set IRQ status\n");
        }
        /* Since PCI INTx IRQ is level triggered we must deassert the line. */
        if (!dev->regs.interrupt_status) {
            virq_set_level(dev->irq_routing_info, false);
        }
    }
}

bool virtio_inject_interrupt(struct virtio_device *dev)
{
    switch (dev->transport_type) {
    case VIRTIO_TRANSPORT_PCI:
        /* PCI INTx IRQ is level triggered. */
        return virq_set_level(dev->irq_routing_info, true);
    case VIRTIO_TRANSPORT_MMIO:
        return virq_inject(dev->irq_routing_info);
    default:
        return false;
    }
}
