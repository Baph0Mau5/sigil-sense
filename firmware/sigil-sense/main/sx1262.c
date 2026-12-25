#include "sx1262.h"
#include <string.h>
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "lora_proto.h"

static const char *TAG = "sx1262";
static spi_device_handle_t s_dev;
static sx_pins_t s_p;
static SemaphoreHandle_t s_irq;
static char s_name[20];
static float s_bw;
static uint8_t s_sf, s_cr, s_pre_hi, s_pre_lo;
static bool s_ldro;
static volatile unsigned s_preambles, s_headers;

// ---- commands (SX1261/2 datasheet, chapter 13) ----
enum {
    CMD_SET_STANDBY = 0x80, CMD_SET_RX = 0x82, CMD_SET_TX = 0x83, CMD_SET_RF_FREQ = 0x86,
    CMD_CALIBRATE = 0x89, CMD_SET_PKT_TYPE = 0x8A, CMD_SET_MOD = 0x8B, CMD_SET_PKT = 0x8C,
    CMD_SET_TX_PARAMS = 0x8E, CMD_SET_BUF_BASE = 0x8F, CMD_SET_PA = 0x95, CMD_SET_REGULATOR = 0x96,
    CMD_SET_TCXO = 0x97, CMD_CAL_IMAGE = 0x98, CMD_SET_DIO2_RF = 0x9D, CMD_SET_DIO_IRQ = 0x08,
    CMD_CLEAR_IRQ = 0x02, CMD_CLEAR_ERR = 0x07, CMD_WRITE_REG = 0x0D, CMD_READ_REG = 0x1D,
    CMD_WRITE_BUF = 0x0E, CMD_READ_BUF = 0x1E, CMD_GET_IRQ = 0x12, CMD_GET_RX_BUF = 0x13,
    CMD_GET_PKT_STATUS = 0x14, CMD_GET_RSSI = 0x15, CMD_GET_ERR = 0x17,
};
enum { IRQ_TX_DONE = 0x001, IRQ_RX_DONE = 0x002, IRQ_PREAMBLE = 0x004, IRQ_HEADER_OK = 0x010, IRQ_HEADER_ERR = 0x020, IRQ_CRC_ERR = 0x040,
       IRQ_CAD_DONE = 0x080, IRQ_CAD_DET = 0x100, IRQ_TIMEOUT = 0x200 };
#define CMD_SET_CAD_PARAMS 0x88
#define CMD_SET_CAD        0xC5
static uint16_t s_last_irq; // flags seen by the last sx_wait_rx (preamble / header: a packet is arriving)
#define REG_SYNC     0x0740
#define REG_IQ       0x0736
#define REG_TX_MOD   0x0889
#define REG_OCP      0x08E7
#define REG_RX_GAIN  0x08AC
#define REG_VERSION  0x0320

static void IRAM_ATTR dio1_isr(void *arg) {
    BaseType_t woke = pdFALSE;
    xSemaphoreGiveFromISR(s_irq, &woke);
    if (woke) portYIELD_FROM_ISR();
}

static bool wait_busy(int ms) {
    for (int i = 0; i < ms * 10; i++) {
        if (!gpio_get_level(s_p.busy)) return true;
        esp_rom_delay_us(100);
    }
    ESP_LOGW(TAG, "busy stuck high");
    return false;
}
// One SPI transaction: the command and its arguments out, the same number of bytes back.
static bool xfer(const uint8_t *tx, uint8_t *rx, size_t n) {
    if (!wait_busy(20)) return false;
    spi_transaction_t t = { .length = n * 8, .tx_buffer = tx, .rx_buffer = rx };
    return spi_device_polling_transmit(s_dev, &t) == ESP_OK;
}
static bool cmd(uint8_t op, const uint8_t *args, size_t n) {
    uint8_t b[16];
    if (n + 1 > sizeof b) return false;
    b[0] = op;
    if (n) memcpy(b + 1, args, n);
    return xfer(b, NULL, n + 1);
}
#define CMD(op, ...) do { const uint8_t a_[] = { __VA_ARGS__ }; cmd((op), a_, sizeof a_); } while (0)
// Read commands: opcode, a status byte, then the data.
static bool cmd_read(uint8_t op, uint8_t *out, size_t n) {
    uint8_t tx[16] = { op }, rx[16];
    if (n + 2 > sizeof tx) return false;
    if (!xfer(tx, rx, n + 2)) return false;
    memcpy(out, rx + 2, n);
    return true;
}
static void reg_write(uint16_t addr, const uint8_t *v, size_t n) {
    uint8_t b[8] = { CMD_WRITE_REG, addr >> 8, addr & 0xff };
    memcpy(b + 3, v, n);
    xfer(b, NULL, n + 3);
}
static void reg_read(uint16_t addr, uint8_t *v, size_t n) {
    uint8_t tx[24] = { CMD_READ_REG, addr >> 8, addr & 0xff }, rx[24];
    if (n + 4 > sizeof tx) return;
    xfer(tx, rx, n + 4);
    memcpy(v, rx + 4, n);
}
static void reg_set(uint16_t addr, uint8_t mask, bool on) {
    uint8_t v;
    reg_read(addr, &v, 1);
    v = on ? (v | mask) : (v & ~mask);
    reg_write(addr, &v, 1);
}
static uint16_t irq_get(void) { uint8_t b[2] = { 0 }; cmd_read(CMD_GET_IRQ, b, 2); return (uint16_t)(b[0] << 8 | b[1]); }
static void irq_clear(void) { CMD(CMD_CLEAR_IRQ, 0xFF, 0xFF); }

void sx_standby(void) { CMD(CMD_SET_STANDBY, 0x00); }        // RC oscillator

// ---- RF front end (Heltec WiFi LoRa 32 V4: GC1109 or KCT8103L between the SX1262 and the antenna) ----
// Same detection and switching as Meshtastic's LoRaFEMInterface (heltec_v4): VFEM power on GPIO 7,
// GPIO 2 read as an input tells the chips apart (HIGH = KCT8103L, LOW = GC1109), then drives their
// enable; GC1109 CPS (GPIO 46) high = PA on for transmit; KCT8103L CTX (GPIO 5) low = receive LNA,
// high = transmit. The PA adds ~11 dB at the SX1262 levels we use, so the chip is set that much lower.
#ifdef SIGIL_LORA_FEM_HELTECV4
#define FEM_POWER 7
#define FEM_CSD   2
#define FEM_CPS   46
#define FEM_CTX   5
#define FEM_GAIN_DB 11
static enum { FEM_NONE, FEM_GC1109, FEM_KCT8103L } s_fem;
static void fem_init(void) {
    gpio_set_direction(FEM_POWER, GPIO_MODE_OUTPUT); gpio_set_level(FEM_POWER, 1);
    vTaskDelay(pdMS_TO_TICKS(2));
    gpio_reset_pin(FEM_CSD); gpio_set_direction(FEM_CSD, GPIO_MODE_INPUT);
    vTaskDelay(pdMS_TO_TICKS(2));
    s_fem = gpio_get_level(FEM_CSD) ? FEM_KCT8103L : FEM_GC1109;
    gpio_set_direction(FEM_CSD, GPIO_MODE_OUTPUT); gpio_set_level(FEM_CSD, 1);
    if (s_fem == FEM_KCT8103L) { gpio_set_direction(FEM_CTX, GPIO_MODE_OUTPUT); gpio_set_level(FEM_CTX, 0); }
    else { gpio_set_direction(FEM_CPS, GPIO_MODE_OUTPUT); gpio_set_level(FEM_CPS, 0); }
    ESP_LOGI(TAG, "front end: %s", s_fem == FEM_KCT8103L ? "KCT8103L" : "GC1109");
}
static bool s_lna = true;   // KCT8103L receive LNA (off = bypass)
static void fem_tx(bool on) {
    if (s_fem == FEM_KCT8103L) gpio_set_level(FEM_CTX, on || !s_lna ? 1 : 0);   // receive: LNA in unless bypassed
    else if (s_fem == FEM_GC1109) gpio_set_level(FEM_CPS, on ? 1 : 0);
}
const char *sx_fem_name(void) { return s_fem == FEM_KCT8103L ? "KCT8103L" : s_fem == FEM_GC1109 ? "GC1109" : "none"; }
bool sx_fem_lna(int on) { if (on >= 0) { s_lna = on; fem_tx(false); } return s_fem == FEM_KCT8103L ? s_lna : true; }
#else
#define FEM_GAIN_DB 0
static void fem_init(void) {}
static void fem_tx(bool on) { (void)on; }
const char *sx_fem_name(void) { return "none"; }
bool sx_fem_lna(int on) { (void)on; return true; }
#endif

bool sx_init(const sx_pins_t *pins) {
    s_p = *pins;
    // Vext (Heltec) is switched on in board_power_on, before this runs.
    fem_init();
    gpio_config_t in = { .pin_bit_mask = 1ULL << s_p.busy, .mode = GPIO_MODE_INPUT };
    gpio_config(&in);
    gpio_set_direction(s_p.rst, GPIO_MODE_OUTPUT);
    gpio_set_level(s_p.rst, 0); vTaskDelay(pdMS_TO_TICKS(2));
    gpio_set_level(s_p.rst, 1); vTaskDelay(pdMS_TO_TICKS(10));
    spi_device_interface_config_t dev = { .clock_speed_hz = 8 * 1000 * 1000, .mode = 0,
                                          .spics_io_num = s_p.cs, .queue_size = 1 };
    if (spi_bus_add_device((spi_host_device_t)s_p.host, &dev, &s_dev) != ESP_OK) { ESP_LOGE(TAG, "SPI setup failed"); return false; }
    if (!wait_busy(50)) return false;
    char v[17] = { 0 };
    reg_read(REG_VERSION, (uint8_t *)v, 16);
    for (int i = 0; i < 16; i++) if (v[i] < 32 || v[i] > 126) v[i] = 0;
    strlcpy(s_name, v, sizeof s_name);
    if (strncmp(s_name, "SX126", 5) && strncmp(s_name, "LLCC68", 6)) {
        ESP_LOGW(TAG, "no SX126x answered (version \"%s\")", s_name);
        return false;
    }
    sx_standby();
    // TCXO supply on DIO3 (1.8 V -> code 2, 3.0 V -> code 6); startup time 5 ms in 15.625 us steps.
    uint8_t vcode = s_p.tcxo_v >= 3.25f ? 7 : s_p.tcxo_v >= 2.95f ? 6 : s_p.tcxo_v >= 2.65f ? 5 :
                    s_p.tcxo_v >= 2.35f ? 4 : s_p.tcxo_v >= 2.15f ? 3 : s_p.tcxo_v >= 1.65f ? 2 : 1;
    CMD(CMD_SET_TCXO, vcode, 0x00, 0x01, 0x40);
    CMD(CMD_CALIBRATE, 0x7F);                                 // everything, now on the TCXO
    vTaskDelay(pdMS_TO_TICKS(10));
    wait_busy(50);
    CMD(CMD_CLEAR_ERR, 0x00, 0x00);
    CMD(CMD_SET_REGULATOR, 0x01);                             // DC-DC
    CMD(CMD_SET_DIO2_RF, 0x01);                               // DIO2 drives the antenna switch
    CMD(CMD_SET_PKT_TYPE, 0x01);                              // LoRa
    CMD(CMD_CAL_IMAGE, 0xE1, 0xE9);                           // 902-928 MHz
    CMD(CMD_SET_PA, 0x04, 0x07, 0x00, 0x01);                  // SX1262 PA, up to +22 dBm
    uint8_t ocp = 0x38; reg_write(REG_OCP, &ocp, 1);          // 140 mA
    CMD(CMD_SET_BUF_BASE, 0x00, 0x00);
    uint8_t gain = 0x96; reg_write(REG_RX_GAIN, &gain, 1);    // boosted receive gain
    // DIO1 wakes us for finished packets; preamble and header flags are only counted, as a
    // sign of LoRa activity on the preset even when nothing decodes.
    uint16_t mask = IRQ_TX_DONE | IRQ_RX_DONE | IRQ_HEADER_ERR | IRQ_CRC_ERR | IRQ_TIMEOUT | IRQ_CAD_DONE;
    uint16_t all = mask | IRQ_PREAMBLE | IRQ_HEADER_OK | IRQ_CAD_DET;   // the chip only latches enabled flags
    CMD(CMD_SET_DIO_IRQ, all >> 8, all & 0xff, mask >> 8, mask & 0xff, 0, 0, 0, 0);
    irq_clear();
    s_irq = xSemaphoreCreateBinary();
    gpio_config_t d1 = { .pin_bit_mask = 1ULL << s_p.dio1, .mode = GPIO_MODE_INPUT, .intr_type = GPIO_INTR_POSEDGE };
    gpio_config(&d1);
    gpio_install_isr_service(0);
    gpio_isr_handler_add(s_p.dio1, dio1_isr, NULL);
    uint8_t err[2] = { 0 };
    cmd_read(CMD_GET_ERR, err, 2);
    ESP_LOGI(TAG, "%s ready, TCXO %.1f V, device errors 0x%02x%02x", s_name, s_p.tcxo_v, err[0], err[1]);
    return true;
}

const char *sx_chip_name(void) { return s_name; }
void sx_counts(unsigned *preambles, unsigned *headers) { *preambles = s_preambles; *headers = s_headers; }

bool sx_set_freq(double mhz) {
    uint32_t frf = (uint32_t)(mhz * 1e6 * (double)(1u << 25) / 32e6 + 0.5);
    CMD(CMD_SET_RF_FREQ, frf >> 24, frf >> 16, frf >> 8, frf);
    return true;
}

static void pkt_params(uint8_t len) {
    CMD(CMD_SET_PKT, s_pre_hi, s_pre_lo, 0x00 /* explicit header */, len, 0x01 /* CRC on */, 0x00 /* standard IQ */);
}

bool sx_config(double freq, float bw, uint8_t sf, uint8_t cr, uint8_t sync, uint16_t preamble) {
    int code = lp_bw_code(bw);
    if (code < 0 || sf < 5 || sf > 12 || cr < 5 || cr > 8) return false;
    sx_standby();
    sx_set_freq(freq);
    s_bw = bw; s_sf = sf; s_cr = cr; s_ldro = lp_ldro(sf, bw);
    s_pre_hi = preamble >> 8; s_pre_lo = preamble & 0xff;
    CMD(CMD_SET_MOD, sf, (uint8_t)code, (uint8_t)(cr - 4), s_ldro ? 1 : 0);
    pkt_params(0xFF);
    uint8_t sw[2];
    lp_sync_regs(sync, sw);
    reg_write(REG_SYNC, sw, 2);
    reg_set(REG_TX_MOD, 0x04, bw < 499.0f);                   // errata 15.1: 500 kHz modulation quality
    reg_set(REG_IQ, 0x04, true);                              // errata 15.4: standard IQ polarity
    return true;
}

void sx_rx(void) {
    fem_tx(false);
    irq_clear();
    xSemaphoreTake(s_irq, 0);
    CMD(CMD_SET_RX, 0xFF, 0xFF, 0xFF);                        // continuous
}

int sx_wait_rx(uint8_t *buf, size_t cap, int *rssi, float *snr, TickType_t ticks) {
    // The DIO1 edge wakes us; also look at the IRQ register in case an edge was missed.
    bool woke = xSemaphoreTake(s_irq, ticks) == pdTRUE || gpio_get_level(s_p.dio1);
    uint16_t irq = irq_get();
    s_last_irq = irq;
    if (irq & IRQ_PREAMBLE) s_preambles++;
    if (irq & IRQ_HEADER_OK) s_headers++;
    if (!woke) {                                          // only the counting flags: clear those
        if (irq & (IRQ_PREAMBLE | IRQ_HEADER_OK)) CMD(CMD_CLEAR_IRQ, 0x00, IRQ_PREAMBLE | IRQ_HEADER_OK);
        return 0;
    }
    irq_clear();
    if (!(irq & IRQ_RX_DONE)) return 0;
    if (irq & (IRQ_CRC_ERR | IRQ_HEADER_ERR)) return -1;
    uint8_t st[2] = { 0 };
    cmd_read(CMD_GET_RX_BUF, st, 2);
    size_t n = st[0];
    if (n > cap) n = cap;
    if (n) {
        static uint8_t tx[258], rx[258];
        memset(tx, 0, n + 3);
        tx[0] = CMD_READ_BUF; tx[1] = st[1];
        xfer(tx, rx, n + 3);
        memcpy(buf, rx + 3, n);
    }
    uint8_t ps[3] = { 0 };
    cmd_read(CMD_GET_PKT_STATUS, ps, 3);
    *rssi = -(int)ps[0] / 2;
    *snr = (int8_t)ps[1] / 4.0f;
    return (int)n;
}

uint16_t sx_last_irq(void) { return s_last_irq; }
bool sx_arriving(void) { return (s_last_irq & (IRQ_PREAMBLE | IRQ_HEADER_OK)) && !(s_last_irq & IRQ_RX_DONE); }

// Channel activity detection on the current settings. Detected: receive for up to rx_timeout_ms,
// started here right after the check, so sx_wait_rx then gets the packet. Not detected: standby.
// Tried on the Heltec V4 (2026-11-29, `lora cadpoll SOCAL`): the chip's own CAD_RX exit mode
// detected (43 hits in 150 s) but then never received or timed out, so it is off by default.
// CAD then a timed receive works, but costs ~1-2 ms: fine for Meshtastic LongFast (~131 ms
// preamble), too slow for MeshCore SF7 (~16 ms preamble), which dual mode never checks this way. Parameters as Semtech's AN1200.48 tables and RadioLib: 2 symbols at SF10+, 4 below;
// detection peak SF+16 at SF10+ (fewer false hits), SF+13 below; minimum 10.
static bool s_cad_rx = false; // CAD exit mode: the chip goes into receive itself (CAD_RX) / we start it (default)
void sx_cad_mode(bool chip_rx) { s_cad_rx = chip_rx; }
int sx_cad(unsigned rx_timeout_ms) {
    // Settle first. Straight after a hop (sx_config) the check false-triggered ~40% of the time on
    // LongFast (Heltec V4, 2026-11-29) against 0.5% when parked: lock the synthesizer on the new
    // frequency (FS mode) and give it time before correlating.
    cmd(0xC1 /* SetFs */, NULL, 0);
    esp_rom_delay_us(1500);
    uint8_t sym = s_sf >= 10 ? 0x01 : 0x02;
    uint8_t peak = (uint8_t)(s_sf >= 10 ? s_sf + 16 : s_sf + 13);
    uint32_t to = rx_timeout_ms * 64u;                       // 15.625 us steps
    CMD(CMD_SET_CAD_PARAMS, sym, peak, 10, s_cad_rx ? 0x01 : 0x00, (uint8_t)(to >> 16), (uint8_t)(to >> 8), (uint8_t)to);
    fem_tx(false);
    irq_clear();
    xSemaphoreTake(s_irq, 0);
    cmd(CMD_SET_CAD, NULL, 0);
    uint16_t irq = 0;
    TickType_t end = xTaskGetTickCount() + pdMS_TO_TICKS(80);
    while (!(irq & IRQ_CAD_DONE) && (int32_t)(end - xTaskGetTickCount()) > 0) {
        xSemaphoreTake(s_irq, pdMS_TO_TICKS(5));
        irq = irq_get();
    }
    CMD(CMD_CLEAR_IRQ, (uint8_t)((IRQ_CAD_DONE | IRQ_CAD_DET) >> 8), (uint8_t)(IRQ_CAD_DONE | IRQ_CAD_DET));
    if (!(irq & IRQ_CAD_DONE)) { sx_standby(); return -1; }
    if (!(irq & IRQ_CAD_DET)) return 0;
    if (s_cad_rx) return 1;                                   // the chip is already receiving
    irq_clear();
    xSemaphoreTake(s_irq, 0);
    CMD(CMD_SET_RX, (uint8_t)(to >> 16), (uint8_t)(to >> 8), (uint8_t)to);   // timed: stops at the header, or gives up
    return 1;
}

bool sx_tx(const uint8_t *buf, size_t n, int power, unsigned timeout_ms) {
    if (n > 255) return false;
    power -= FEM_GAIN_DB;                                     // `power` is what leaves the antenna port
    if (power > 22) power = 22;
    if (power < -9) power = -9;
    sx_standby();
    CMD(CMD_SET_TX_PARAMS, (uint8_t)(int8_t)power, 0x04);     // 200 us ramp
    pkt_params((uint8_t)n);
    static uint8_t b[258];
    b[0] = CMD_WRITE_BUF; b[1] = 0x00;
    memcpy(b + 2, buf, n);
    xfer(b, NULL, n + 2);
    irq_clear();
    xSemaphoreTake(s_irq, 0);
    fem_tx(true);
    CMD(CMD_SET_TX, 0x00, 0x00, 0x00);                        // no timeout: one packet
    bool done = false;
    TickType_t end = xTaskGetTickCount() + pdMS_TO_TICKS(timeout_ms);
    while (!done && (int32_t)(end - xTaskGetTickCount()) > 0) {
        xSemaphoreTake(s_irq, pdMS_TO_TICKS(50));
        if (irq_get() & IRQ_TX_DONE) done = true;
    }
    fem_tx(false);
    irq_clear();
    pkt_params(0xFF);
    sx_standby();
    if (!done) ESP_LOGW(TAG, "transmit did not finish in %u ms", timeout_ms);
    return done;
}

int sx_rssi_inst(void) {
    uint8_t r = 0;
    cmd_read(CMD_GET_RSSI, &r, 1);
    return -(int)r / 2;
}
