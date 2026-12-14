// Battery: a fuel gauge (MAX17048 on I2C; boards.conf periph "gauge=max17048" and
// "i2c=<sda>:<scl>"), the cell voltage on an ADC pin (periph "battadc=<gpio>:<divider>"),
// or on an ADS1115 I2C ADC's channel 0 (periph "battads=<addr>:<divider>").
// Compiles to stubs on boards with neither.
#pragma once
#include <stdbool.h>

typedef struct {
    bool present;       // the gauge answered on the bus
    int pct;            // state of charge, 0..100
    int mv;             // cell voltage
    bool charging;      // charge rate is clearly positive
} battery_t;

void battery_start(void);            // probes the gauge and starts reading it every few seconds
void battery_get(battery_t *out);    // latest reading (present = false if no gauge)
