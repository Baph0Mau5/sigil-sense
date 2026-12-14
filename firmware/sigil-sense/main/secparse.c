#include "secparse.h"

#define CAP_PRIVACY 0x0010

// AKM suite selectors (last byte of the 00-0F-AC-xx OUI+type).
#define AKM_PSK     2
#define AKM_FT_PSK  4
#define AKM_PSK_256 6
#define AKM_SAE     8
#define AKM_FT_SAE  9
#define AKM_OWE    18

const char *wifi_security(uint16_t caps, const uint8_t *tagged, int len) {
    int have_rsn = 0, have_wpa = 0;
    int sae = 0, psk = 0, owe = 0;

    for (int i = 0; i + 2 <= len;) {
        uint8_t id = tagged[i];
        uint8_t elen = tagged[i + 1];
        const uint8_t *d = tagged + i + 2;
        if (i + 2 + elen > len) break;

        if (id == 48 && elen >= 8) {                 // RSN IE
            have_rsn = 1;
            int p = 2;                                // skip version
            uint16_t pcs = (elen >= p + 4) ? (d[p + 2] | 0) : 0; (void)pcs;
            p += 4;                                   // group cipher suite
            if (p + 2 <= elen) {
                int pc = d[p] | (d[p + 1] << 8);
                p += 2 + 4 * pc;                      // skip pairwise cipher list
                if (p + 2 <= elen) {
                    int akc = d[p] | (d[p + 1] << 8);
                    p += 2;
                    for (int a = 0; a < akc && p + 4 <= elen; a++, p += 4) {
                        if (d[p] == 0x00 && d[p + 1] == 0x0f && d[p + 2] == 0xac) {
                            switch (d[p + 3]) {
                                case AKM_SAE: case AKM_FT_SAE: sae = 1; break;
                                case AKM_PSK: case AKM_FT_PSK: case AKM_PSK_256: psk = 1; break;
                                case AKM_OWE: owe = 1; break;
                            }
                        }
                    }
                }
            }
        } else if (id == 221 && elen >= 4 &&          // vendor-specific: WPA (Microsoft OUI)
                   d[0] == 0x00 && d[1] == 0x50 && d[2] == 0xf2 && d[3] == 0x01) {
            have_wpa = 1;
        }
        i += 2 + elen;
    }

    if (have_rsn) {
        if (sae && psk) return "WPA2/WPA3";
        if (sae) return "WPA3";
        if (owe) return "OWE";
        return "WPA2";
    }
    if (have_wpa) return "WPA";
    if (caps & CAP_PRIVACY) return "WEP";
    return "OPEN";
}
