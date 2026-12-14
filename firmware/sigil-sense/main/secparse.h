// Derive a Wi-Fi security label from a beacon/probe-response capability field and tagged IEs.
#ifndef SIGIL_SECPARSE_H
#define SIGIL_SECPARSE_H
#include <stdint.h>

// caps = 802.11 capability info field (host byte order).
// tagged/len = the tagged-parameters region of the frame body (after the fixed 12 bytes).
// Returns a static string: "OPEN","WEP","WPA","WPA2","WPA3","WPA2/WPA3".
const char *wifi_security(uint16_t caps, const uint8_t *tagged, int len);

#endif
