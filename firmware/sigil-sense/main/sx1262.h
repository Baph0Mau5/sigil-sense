// Semtech SX1262 LoRa radio, on the shared SPI bus (LilyGo T-Deck) or its own (Wio Tracker L2). Only what Sigil needs:
// receive continuously on one preset, read packets with their RSSI/SNR, transmit one packet,
// and read the instantaneous RSSI for a band sweep. Not thread safe: one task drives it.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "freertos/FreeRTOS.h"

// host = the SPI host the radio is on (SPI2_HOST shared with the screen, or its own bus).
typedef struct { int host, cs, busy, rst, dio1; float tcxo_v; } sx_pins_t;
// Resets the chip and sets it up for LoRa with a TCXO on DIO3 and the antenna switch on DIO2.
// Returns false if the chip does not answer.
bool sx_init(const sx_pins_t *pins);
// Tunes and sets the modulation; the radio is left in standby.
bool sx_config(double freq_mhz, float bw_khz, uint8_t sf, uint8_t cr, uint8_t sync, uint16_t preamble);
bool sx_set_freq(double freq_mhz);
void sx_rx(void);                          // receive continuously until told otherwise
void sx_standby(void);
// Waits up to ticks for a received packet. Returns its length (copied to buf), 0 on timeout,
// -1 for a packet that failed its CRC or header check.
int sx_wait_rx(uint8_t *buf, size_t cap, int *rssi, float *snr, TickType_t ticks);
// Sends one packet and waits for it to finish (up to timeout_ms); leaves the radio in standby.
bool sx_tx(const uint8_t *buf, size_t n, int power_dbm, unsigned timeout_ms);
int sx_rssi_inst(void);                    // dBm, while receiving
// Channel activity detection (1 = LoRa preamble seen: now receiving for up to rx_timeout_ms;
// 0 = none, radio in standby; -1 = the chip did not finish).
int sx_cad(unsigned rx_timeout_ms);
void sx_cad_mode(bool chip_rx);   // true: the chip's CAD_RX exit mode (did not work here), false (default): CAD, then a timed receive
// The last sx_wait_rx saw a preamble or header without a finished packet: one is arriving.
bool sx_arriving(void);
uint16_t sx_last_irq(void);
// RF front end (Heltec V4): its name, and the KCT8103L receive LNA (on: 1/0 sets, -1 reads).
const char *sx_fem_name(void);
bool sx_fem_lna(int on);
const char *sx_chip_name(void);            // version string read at init
// LoRa preambles and valid headers seen since start (activity even when nothing decodes).
void sx_counts(unsigned *preambles, unsigned *headers);
