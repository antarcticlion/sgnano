// MCULINK ファームウェアドライバ（2026-12-20、ABI 5.51）。
// 本流 sgnano とヘッドレス sgcore の両方で共通利用する。
// ../mculink（MIT）のリンク層 + RP2350 PIO/DMA・ネイティブ SPI/DMA ポート + メモリ内ループバックを提供。
// SMP セーフ（mb_mutex）で、利用可能 PIO は userio_pio_available_mask()、保護ピンは userio_pin_ok() で制御する。
#include <stdlib.h>
#include <string.h>
#include "gpio/userio.h"
#include "hardware/gpio.h"
#include "hardware/pio.h"
#include "hardware/spi.h"
#include "hardware/sync.h"
#include "mculink/ml_link.h"
#include "mculink/ml_port_rp2.h"
#include "mem/vmem.h"
#include "pico/time.h"
#include "rtos/m33beatos.h"
#include "sgx_api.h"
#ifndef SGNANO_SGCORE
#include "input/usbkbd.h"
#endif

#define ML_MAX_HANDLES 4u
#define ML_RXQ_LEN 8u
#define ML_DEFAULT_MTU 512u
#define ML_MAX_MTU 1024u
#define ML_DRV_RX_BUF_SIZE 2048u

typedef struct {
    bool used;
    intptr_t owner;
    uint8_t transport;
    bool has_tx;
    bool has_rx;
    int8_t peer_handle; // LOOPBACK: -1=自己ループバック, 0..3=対向ハンドル
    int8_t rx_ready_pin;
    int8_t tx_ready_pin;

    ml_link_t link;
    ml_tx_driver_t tx_drv;
    ml_rx_driver_t rx_drv;
    ml_flow_ops_t flow_ops;

    uint8_t *tx_buf;
    uint8_t *rx_frame_buf;
    uint8_t *drv_rx_buf;
    ml_ring_t lb_ring;

    uint16_t rxq_max_payload;
    uint8_t *rxq_data;
    uint16_t rxq_len[ML_RXQ_LEN];
    uint8_t rxq_head;
    uint8_t rxq_tail;
    uint8_t rxq_count;
    uint32_t rxq_dropped;

    union {
        ml_rp2_pio_tx_t pio;
        ml_rp2_native_tx_t spi;
    } hw_tx;
    union {
        ml_rp2_pio_rx_t pio;
        ml_rp2_native_rx_t spi;
    } hw_rx __attribute__((aligned(ML_RP2_PIO_RX_RING_WORDS * 4u)));
} ml_slot_t;

static mb_mutex_t ml_mx;
static volatile bool ml_ready;
static ml_slot_t slots[ML_MAX_HANDLES];

void userio_mculink_init(void) {
    if (ml_ready)
        return;
    mb_mutex_init(&ml_mx, "mculink");
    memset(slots, 0, sizeof slots);
    ml_ready = true;
}

static void mlock(void) {
    if (!ml_ready) {
        const uint32_t s = save_and_disable_interrupts();
        if (!ml_ready) {
            mb_mutex_init(&ml_mx, "mculink");
            memset(slots, 0, sizeof slots);
            ml_ready = true;
        }
        restore_interrupts(s);
    }
    mb_mutex_lock_always(&ml_mx);
}
static void munlock(void) {
    if (ml_ready)
        (void)mb_mutex_unlock(&ml_mx);
}

static void *ml_alloc(size_t n, const char *name) {
#ifndef SGNANO_SGCORE
    usb_lock();
#endif
    void *p = pmem_alloc(n, 8, VMEM_HEAP_HIGH, name);
#ifndef SGNANO_SGCORE
    usb_unlock();
#endif
    return p;
}
static void ml_free(void *p) {
    if (!p)
        return;
#ifndef SGNANO_SGCORE
    usb_lock();
#endif
    (void)pmem_free(p);
#ifndef SGNANO_SGCORE
    usb_unlock();
#endif
}

static intptr_t cur_owner_key(void) {
    const int id = userio_current_owner();
    if (id >= 0)
        return (intptr_t)(id + 1);
    const mb_task_t *me = mb_self();
    return me ? (intptr_t)me : (intptr_t)-2;
}

static uint32_t now_ms(void) {
    return to_ms_since_boot(get_absolute_time());
}

// ---- ループバック・ダミーの送受信ドライバ ----
static size_t lb_tx_write(void *ctx, const uint8_t *data, size_t len) {
    ml_slot_t *s = (ml_slot_t *)ctx;
    ml_slot_t *dst = s;
    if (s->peer_handle >= 0 && (unsigned)s->peer_handle < ML_MAX_HANDLES) {
        ml_slot_t *p = &slots[s->peer_handle];
        if (!p->used || p->transport != SGX_ML_TRANSPORT_LOOPBACK)
            return 0;
        dst = p;
    }
    return ml_ring_write(&dst->lb_ring, data, len);
}
static void lb_tx_flush(void *ctx) { (void)ctx; }
static void lb_tx_poll(void *ctx) { (void)ctx; }
static bool lb_tx_busy(void *ctx) { (void)ctx; return false; }
static uint32_t lb_caps(void *ctx) { (void)ctx; return ML_CAP_ALL; }

static const ml_tx_driver_ops_t lb_tx_ops = {
    .write = lb_tx_write,
    .flush = lb_tx_flush,
    .poll = lb_tx_poll,
    .busy = lb_tx_busy,
    .capabilities = lb_caps,
};

static size_t lb_rx_read(void *ctx, uint8_t *dst, size_t max) {
    ml_slot_t *s = (ml_slot_t *)ctx;
    return ml_ring_read(&s->lb_ring, dst, max);
}
static size_t lb_rx_free_space(void *ctx) {
    ml_slot_t *s = (ml_slot_t *)ctx;
    return ml_ring_free(&s->lb_ring);
}
static size_t lb_rx_capacity(void *ctx) {
    ml_slot_t *s = (ml_slot_t *)ctx;
    return ml_ring_capacity(&s->lb_ring);
}
static void lb_rx_poll(void *ctx) { (void)ctx; }

static const ml_rx_driver_ops_t lb_rx_ops = {
    .read = lb_rx_read,
    .free_space = lb_rx_free_space,
    .capacity = lb_rx_capacity,
    .poll = lb_rx_poll,
    .capabilities = lb_caps,
};

// 片方向構成（TX_ONLY / RX_ONLY）向けのダミードライバ
static size_t null_tx_write(void *ctx, const uint8_t *data, size_t len) {
    (void)ctx;
    (void)data;
    return len;
}
static const ml_tx_driver_ops_t null_tx_ops = {
    .write = null_tx_write,
    .flush = lb_tx_flush,
    .poll = lb_tx_poll,
    .busy = lb_tx_busy,
    .capabilities = lb_caps,
};
static size_t null_rx_read(void *ctx, uint8_t *dst, size_t max) {
    (void)ctx;
    (void)dst;
    (void)max;
    return 0;
}
static size_t null_rx_space(void *ctx) { (void)ctx; return 1024u; }
static const ml_rx_driver_ops_t null_rx_ops = {
    .read = null_rx_read,
    .free_space = null_rx_space,
    .capacity = null_rx_space,
    .poll = lb_rx_poll,
    .capabilities = lb_caps,
};

// ---- GPIO フロー制御 ----
static void flow_set_rx_ready(void *ctx, bool ready) {
    const ml_slot_t *s = (const ml_slot_t *)ctx;
    if (s->rx_ready_pin >= 0)
        gpio_put((uint)s->rx_ready_pin, ready);
}
static bool flow_get_tx_ready(void *ctx) {
    const ml_slot_t *s = (const ml_slot_t *)ctx;
    if (s->tx_ready_pin >= 0)
        return gpio_get((uint)s->tx_ready_pin);
    return true;
}

// ---- 受信データコールバック（mlock 保持中に呼ばれる）----
static void on_data_cb(void *user, const uint8_t *payload, size_t len,
                       const ml_rx_meta_t *meta) {
    (void)meta;
    ml_slot_t *s = (ml_slot_t *)user;
    if (!s || !s->rxq_data || len > s->rxq_max_payload)
        return;
    if (s->rxq_count >= ML_RXQ_LEN) {
        s->rxq_dropped++;
        return;
    }
    uint8_t *dst = s->rxq_data + (size_t)s->rxq_tail * s->rxq_max_payload;
    if (len > 0)
        memcpy(dst, payload, len);
    s->rxq_len[s->rxq_tail] = (uint16_t)len;
    s->rxq_tail = (uint8_t)((s->rxq_tail + 1u) % ML_RXQ_LEN);
    s->rxq_count++;
}

static unsigned iface_lanes(uint16_t iface) {
    switch (iface) {
    case SGX_ML_IF_SPI_X1: return 1u;
    case SGX_ML_IF_SPI_X2: return 2u;
    case SGX_ML_IF_SPI_X4: return 4u;
    case SGX_ML_IF_SPI_X8: return 8u;
    case SGX_ML_IF_SPI_X16: return 16u;
    case SGX_ML_IF_DVP8: return 8u;
    default: return 0u;
    }
}

static PIO unit_to_pio(uint8_t u) {
    if (u > 2u)
        return NULL;
    if ((userio_pio_available_mask() & (1u << u)) == 0u)
        return NULL;
    if (u == 0) return pio0;
    if (u == 1) return pio1;
    return pio2;
}

static spi_inst_t *unit_to_spi(uint8_t u) {
    if (u == 0) return spi0;
    if (u == 1) return spi1;
    return NULL;
}

static int ml_status_to_sgx(ml_status_t st) {
    switch (st) {
    case ML_OK: return 0;
    case ML_ERR_NOMEM: return -SGX_ENOMEM;
    case ML_ERR_NO_SPACE:
    case ML_ERR_BUSY: return -SGX_EBUSY;
    case ML_ERR_UNSUPPORTED: return -SGX_ENOTSUP;
    case ML_ERR_IO: return -SGX_EIO;
    default: return -SGX_EINVAL;
    }
}

static bool check_pin_range(int8_t base, unsigned count) {
    if (base < 0)
        return false;
    for (unsigned i = 0; i < count; i++) {
        if (!userio_pin_ok((unsigned)base + i))
            return false;
    }
    return true;
}

static void slot_close_locked(unsigned idx) {
    ml_slot_t *s = &slots[idx];
    if (!s->used)
        return;
    ml_link_stop(&s->link);
    if (s->transport == SGX_ML_TRANSPORT_RP2_PIO) {
        if (s->has_tx)
            ml_rp2_pio_tx_deinit(&s->hw_tx.pio);
        if (s->has_rx)
            ml_rp2_pio_rx_deinit(&s->hw_rx.pio);
    } else if (s->transport == SGX_ML_TRANSPORT_RP2_SPI) {
        if (s->has_tx)
            ml_rp2_native_tx_deinit(&s->hw_tx.spi);
        if (s->has_rx)
            ml_rp2_native_rx_deinit(&s->hw_rx.spi);
    } else if (s->transport == SGX_ML_TRANSPORT_LOOPBACK) {
        if (s->peer_handle >= 0 && (unsigned)s->peer_handle < ML_MAX_HANDLES) {
            ml_slot_t *p = &slots[s->peer_handle];
            if (p->used && p->peer_handle == (int8_t)idx)
                p->peer_handle = -1;
        }
    }
    if (s->rx_ready_pin >= 0) {
        gpio_init((uint)s->rx_ready_pin);
        gpio_disable_pulls((uint)s->rx_ready_pin);
    }
    if (s->tx_ready_pin >= 0) {
        gpio_init((uint)s->tx_ready_pin);
        gpio_disable_pulls((uint)s->tx_ready_pin);
    }
    ml_free(s->tx_buf);
    ml_free(s->rx_frame_buf);
    ml_free(s->drv_rx_buf);
    ml_free(s->rxq_data);
    memset(s, 0, sizeof *s);
}

int userio_mculink_open(const struct sgx_mculink_cfg *cfg) {
    if (!cfg)
        return -SGX_EINVAL;
    const uint16_t iface = cfg->iface ? cfg->iface : SGX_ML_IF_SPI_X1;
    const unsigned lanes = iface_lanes(iface);
    if (!lanes)
        return -SGX_EINVAL;
    const uint16_t mtu = cfg->max_payload ? cfg->max_payload : ML_DEFAULT_MTU;
    if (mtu > ML_MAX_MTU)
        return -SGX_EINVAL;
    const bool want_tx = !(cfg->flags & SGX_ML_F_RX_ONLY);
    const bool want_rx = !(cfg->flags & SGX_ML_F_TX_ONLY);
    if (!want_tx && !want_rx)
        return -SGX_EINVAL;

    if (cfg->rx_ready_pin >= 0 && !userio_pin_ok((unsigned)cfg->rx_ready_pin))
        return -SGX_EACCES;
    if (cfg->tx_ready_pin >= 0 && !userio_pin_ok((unsigned)cfg->tx_ready_pin))
        return -SGX_EACCES;

    if (cfg->transport == SGX_ML_TRANSPORT_RP2_PIO) {
        if (want_tx) {
            if (!unit_to_pio(cfg->tx_unit))
                return -SGX_EACCES;
            if (!check_pin_range(cfg->tx_data_pin, lanes) ||
                cfg->tx_sck_pin < 0 || !userio_pin_ok((unsigned)cfg->tx_sck_pin) ||
                (cfg->tx_cs_pin >= 0 && !userio_pin_ok((unsigned)cfg->tx_cs_pin)))
                return -SGX_EACCES;
        }
        if (want_rx) {
            if (!unit_to_pio(cfg->rx_unit))
                return -SGX_EACCES;
            if (!check_pin_range(cfg->rx_data_pin, lanes) ||
                cfg->rx_sck_pin < 0 || !userio_pin_ok((unsigned)cfg->rx_sck_pin))
                return -SGX_EACCES;
        }
    } else if (cfg->transport == SGX_ML_TRANSPORT_RP2_SPI) {
        if (iface != SGX_ML_IF_SPI_X1)
            return -SGX_EINVAL;
        if (want_tx) {
            if (!unit_to_spi(cfg->tx_unit))
                return -SGX_EINVAL;
            if (cfg->tx_data_pin < 0 || !userio_pin_ok((unsigned)cfg->tx_data_pin) ||
                cfg->tx_sck_pin < 0 || !userio_pin_ok((unsigned)cfg->tx_sck_pin) ||
                (cfg->tx_cs_pin >= 0 && !userio_pin_ok((unsigned)cfg->tx_cs_pin)))
                return -SGX_EACCES;
        }
        if (want_rx) {
            if (!unit_to_spi(cfg->rx_unit))
                return -SGX_EINVAL;
            if (cfg->rx_data_pin < 0 || !userio_pin_ok((unsigned)cfg->rx_data_pin) ||
                cfg->rx_sck_pin < 0 || !userio_pin_ok((unsigned)cfg->rx_sck_pin) ||
                cfg->rx_cs_pin < 0 || !userio_pin_ok((unsigned)cfg->rx_cs_pin))
                return -SGX_EACCES;
        }
    } else if (cfg->transport != SGX_ML_TRANSPORT_LOOPBACK) {
        return -SGX_EINVAL;
    }

    mlock();
    int slot_idx = -1;
    for (unsigned i = 0; i < ML_MAX_HANDLES; i++) {
        if (!slots[i].used) {
            slot_idx = (int)i;
            break;
        }
    }
    if (slot_idx < 0) {
        munlock();
        return -SGX_EBUSY;
    }

    if (cfg->transport == SGX_ML_TRANSPORT_LOOPBACK && cfg->peer_handle >= 0) {
        if ((unsigned)cfg->peer_handle >= ML_MAX_HANDLES ||
            !slots[cfg->peer_handle].used ||
            slots[cfg->peer_handle].transport != SGX_ML_TRANSPORT_LOOPBACK) {
            munlock();
            return -SGX_EINVAL;
        }
    }

    ml_slot_t *s = &slots[slot_idx];
    memset(s, 0, sizeof *s);
    s->used = true;
    s->owner = cur_owner_key();
    s->transport = cfg->transport;
    s->peer_handle = -1;
    s->rx_ready_pin = -1;
    s->tx_ready_pin = -1;

    const size_t tx_buf_sz = (size_t)mtu * 2u + 512u;
    const size_t rx_frame_sz = (size_t)mtu + 64u;
    s->tx_buf = (uint8_t *)ml_alloc(tx_buf_sz, "ml_tx");
    s->rx_frame_buf = (uint8_t *)ml_alloc(rx_frame_sz, "ml_rx");
    s->drv_rx_buf = (uint8_t *)ml_alloc(ML_DRV_RX_BUF_SIZE, "ml_drv");
    s->rxq_data = (uint8_t *)ml_alloc((size_t)ML_RXQ_LEN * mtu, "ml_rxq");
    if (!s->tx_buf || !s->rx_frame_buf || !s->drv_rx_buf || !s->rxq_data) {
        slot_close_locked((unsigned)slot_idx);
        munlock();
        return -SGX_ENOMEM;
    }
    s->rxq_max_payload = mtu;

    const ml_phy_config_t phy = {
        .iface = (ml_iface_t)iface,
        .word_bits = cfg->word_bits ? cfg->word_bits : 8u,
        .clock_hz = cfg->clock_hz ? cfg->clock_hz : 1000000u,
        .spi_mode = cfg->spi_mode,
        .dvp_flags = 0u,
    };

    ml_status_t st = ML_OK;
    if (cfg->transport == SGX_ML_TRANSPORT_LOOPBACK) {
        ml_ring_init(&s->lb_ring, s->drv_rx_buf, ML_DRV_RX_BUF_SIZE);
        s->tx_drv.ops = &lb_tx_ops;
        s->tx_drv.ctx = s;
        s->rx_drv.ops = &lb_rx_ops;
        s->rx_drv.ctx = s;
        s->has_tx = true;
        s->has_rx = true;
        if (cfg->peer_handle >= 0) {
            s->peer_handle = cfg->peer_handle;
            slots[cfg->peer_handle].peer_handle = (int8_t)slot_idx;
        }
    } else if (cfg->transport == SGX_ML_TRANSPORT_RP2_PIO) {
        if (want_tx) {
            const ml_rp2_pio_tx_cfg_t tcfg = {
                .pio = unit_to_pio(cfg->tx_unit),
                .sm = ML_RP2_SM_AUTO,
                .data_base = (uint8_t)cfg->tx_data_pin,
                .sck_pin = (uint8_t)cfg->tx_sck_pin,
                .cs_pin = cfg->tx_cs_pin,
                .href_pin = ML_RP2_PIN_NONE,
                .vsync_pin = ML_RP2_PIN_NONE,
                .reverse_lanes = (cfg->flags & SGX_ML_F_TX_REVERSE) != 0,
                .phy = phy,
            };
            st = ml_rp2_pio_tx_init(&s->hw_tx.pio, &tcfg);
            if (st != ML_OK) {
                slot_close_locked((unsigned)slot_idx);
                munlock();
                return ml_status_to_sgx(st);
            }
            s->has_tx = true;
            s->tx_drv = ml_rp2_pio_tx_driver(&s->hw_tx.pio);
        } else {
            s->tx_drv.ops = &null_tx_ops;
            s->tx_drv.ctx = s;
        }
        if (want_rx) {
            const ml_rp2_pio_rx_cfg_t rcfg = {
                .pio = unit_to_pio(cfg->rx_unit),
                .sm = ML_RP2_SM_AUTO,
                .data_base = (uint8_t)cfg->rx_data_pin,
                .sck_pin = (uint8_t)cfg->rx_sck_pin,
                .phy = phy,
                .buf = s->drv_rx_buf,
                .buf_size = ML_DRV_RX_BUF_SIZE,
                .clkdiv = 0.0f,
                .reverse_lanes = (cfg->flags & SGX_ML_F_RX_REVERSE) != 0,
            };
            st = ml_rp2_pio_rx_init(&s->hw_rx.pio, &rcfg);
            if (st != ML_OK) {
                slot_close_locked((unsigned)slot_idx);
                munlock();
                return ml_status_to_sgx(st);
            }
            s->has_rx = true;
            s->rx_drv = ml_rp2_pio_rx_driver(&s->hw_rx.pio);
        } else {
            s->rx_drv.ops = &null_rx_ops;
            s->rx_drv.ctx = s;
        }
    } else if (cfg->transport == SGX_ML_TRANSPORT_RP2_SPI) {
        if (want_tx) {
            const ml_rp2_native_tx_cfg_t tcfg = {
                .spi = unit_to_spi(cfg->tx_unit),
                .sck_pin = (uint8_t)cfg->tx_sck_pin,
                .mosi_pin = (uint8_t)cfg->tx_data_pin,
                .cs_pin = cfg->tx_cs_pin,
                .phy = phy,
            };
            st = ml_rp2_native_tx_init(&s->hw_tx.spi, &tcfg);
            if (st != ML_OK) {
                slot_close_locked((unsigned)slot_idx);
                munlock();
                return ml_status_to_sgx(st);
            }
            s->has_tx = true;
            s->tx_drv = ml_rp2_native_tx_driver(&s->hw_tx.spi);
        } else {
            s->tx_drv.ops = &null_tx_ops;
            s->tx_drv.ctx = s;
        }
        if (want_rx) {
            const ml_rp2_native_rx_cfg_t rcfg = {
                .spi = unit_to_spi(cfg->rx_unit),
                .sck_pin = (uint8_t)cfg->rx_sck_pin,
                .rx_pin = (uint8_t)cfg->rx_data_pin,
                .cs_pin = cfg->rx_cs_pin,
                .phy = phy,
                .buf = s->drv_rx_buf,
                .buf_size = ML_DRV_RX_BUF_SIZE,
            };
            st = ml_rp2_native_rx_init(&s->hw_rx.spi, &rcfg);
            if (st != ML_OK) {
                slot_close_locked((unsigned)slot_idx);
                munlock();
                return ml_status_to_sgx(st);
            }
            s->has_rx = true;
            s->rx_drv = ml_rp2_native_rx_driver(&s->hw_rx.spi);
        } else {
            s->rx_drv.ops = &null_rx_ops;
            s->rx_drv.ctx = s;
        }
    }

    const ml_flow_ops_t *fops = NULL;
    if (cfg->rx_ready_pin >= 0 || cfg->tx_ready_pin >= 0) {
        if (cfg->rx_ready_pin >= 0) {
            s->rx_ready_pin = cfg->rx_ready_pin;
            gpio_init((uint)s->rx_ready_pin);
            gpio_set_dir((uint)s->rx_ready_pin, true);
            gpio_put((uint)s->rx_ready_pin, false);
        }
        if (cfg->tx_ready_pin >= 0) {
            s->tx_ready_pin = cfg->tx_ready_pin;
            gpio_init((uint)s->tx_ready_pin);
            gpio_set_dir((uint)s->tx_ready_pin, false);
            gpio_disable_pulls((uint)s->tx_ready_pin);
        }
        s->flow_ops.set_rx_ready = flow_set_rx_ready;
        s->flow_ops.get_tx_ready = flow_get_tx_ready;
        fops = &s->flow_ops;
    }

    const ml_link_config_t lcfg = {
        .tx = &s->tx_drv,
        .rx = &s->rx_drv,
        .flow_ops = fops,
        .flow_ctx = s,
        .tx_buf = s->tx_buf,
        .tx_buf_size = tx_buf_sz,
        .rx_frame_buf = s->rx_frame_buf,
        .rx_frame_buf_size = rx_frame_sz,
        .max_payload = mtu,
        .hello_interval_ms = 20u,
        .keepalive_ms = 0u,
        .peer_timeout_ms = 0u,
        .flow_pause_below = 0u,
        .flow_resume_above = 0u,
        .on_data = on_data_cb,
        .on_state = NULL,
        .user = s,
    };
    st = ml_link_init(&s->link, &lcfg);
    if (st != ML_OK) {
        slot_close_locked((unsigned)slot_idx);
        munlock();
        return ml_status_to_sgx(st);
    }
    ml_link_start(&s->link, now_ms());
    munlock();
    return slot_idx;
}

static ml_slot_t *get_slot_locked(int handle) {
    if (handle < 0 || (unsigned)handle >= ML_MAX_HANDLES)
        return NULL;
    if (!slots[handle].used)
        return NULL;
    return &slots[handle];
}

int userio_mculink_close(int handle) {
    mlock();
    ml_slot_t *s = get_slot_locked(handle);
    if (!s) {
        munlock();
        return -SGX_EINVAL;
    }
    slot_close_locked((unsigned)handle);
    munlock();
    return 0;
}

int userio_mculink_poll(int handle) {
    mlock();
    ml_slot_t *s = get_slot_locked(handle);
    if (!s) {
        munlock();
        return -SGX_EINVAL;
    }
    ml_link_poll(&s->link, now_ms());
    const int st = (int)ml_link_state(&s->link);
    munlock();
    return st;
}

int userio_mculink_send(int handle, const void *data, uint32_t len) {
    if (len > 0 && !data)
        return -SGX_EINVAL;
    mlock();
    ml_slot_t *s = get_slot_locked(handle);
    if (!s) {
        munlock();
        return -SGX_EINVAL;
    }
    const ml_status_t st = ml_link_send(&s->link, data, (size_t)len);
    if (st == ML_OK)
        ml_link_poll(&s->link, now_ms());
    munlock();
    return (st == ML_OK) ? (int)len : ml_status_to_sgx(st);
}

int userio_mculink_recv(int handle, void *buf, uint32_t max_len) {
    if (max_len > 0 && !buf)
        return -SGX_EINVAL;
    mlock();
    ml_slot_t *s = get_slot_locked(handle);
    if (!s) {
        munlock();
        return -SGX_EINVAL;
    }
    if (s->rxq_count == 0)
        ml_link_poll(&s->link, now_ms());
    if (s->rxq_count == 0) {
        munlock();
        return 0;
    }
    const uint16_t flen = s->rxq_len[s->rxq_head];
    const uint32_t copy = (flen < max_len) ? (uint32_t)flen : max_len;
    if (copy > 0) {
        const uint8_t *src =
            s->rxq_data + (size_t)s->rxq_head * s->rxq_max_payload;
        memcpy(buf, src, copy);
    }
    s->rxq_head = (uint8_t)((s->rxq_head + 1u) % ML_RXQ_LEN);
    s->rxq_count--;
    munlock();
    return (int)copy;
}

int userio_mculink_state(int handle) {
    mlock();
    ml_slot_t *s = get_slot_locked(handle);
    const int r = s ? (int)ml_link_state(&s->link) : -SGX_EINVAL;
    munlock();
    return r;
}

int userio_mculink_mtu(int handle) {
    mlock();
    ml_slot_t *s = get_slot_locked(handle);
    int r = -SGX_EINVAL;
    if (s) {
        const uint16_t act = ml_link_active_mtu(&s->link);
        r = (int)(act ? act : ml_link_local_mtu(&s->link));
    }
    munlock();
    return r;
}

int userio_mculink_tx_space(int handle) {
    mlock();
    ml_slot_t *s = get_slot_locked(handle);
    const int r = s ? (int)ml_link_tx_space(&s->link) : -SGX_EINVAL;
    munlock();
    return r;
}

int userio_mculink_stats(int handle, struct sgx_mculink_stats *out) {
    if (!out)
        return -SGX_EINVAL;
    mlock();
    ml_slot_t *s = get_slot_locked(handle);
    if (!s) {
        munlock();
        return -SGX_EINVAL;
    }
    const ml_link_stats_t *st = ml_link_stats(&s->link);
    out->tx_bytes = st->tx_bytes;
    out->rx_bytes = st->rx_bytes;
    out->tx_frames = st->tx_frames;
    out->rx_frames = st->rx_frames;
    out->tx_data_frames = st->tx_data_frames;
    out->rx_data_frames = st->rx_data_frames;
    out->rx_crc_errors = st->rx_crc_errors;
    out->rx_format_errors = st->rx_format_errors;
    out->rx_overflow_errors = st->rx_overflow_errors;
    out->rx_data_dropped = st->rx_data_dropped + s->rxq_dropped;
    out->flow_stalls = st->flow_stalls;
    out->peer_timeouts = st->peer_timeouts;
    munlock();
    return 0;
}

void userio_mculink_release(int owner_id) {
    if (!ml_ready)
        return;
    const intptr_t k =
        (owner_id >= 0) ? (intptr_t)(owner_id + 1) : cur_owner_key();
    mlock();
    for (unsigned i = 0; i < ML_MAX_HANDLES; i++) {
        if (slots[i].used && slots[i].owner == k)
            slot_close_locked(i);
    }
    munlock();
}
