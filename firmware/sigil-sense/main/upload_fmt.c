#include "upload_fmt.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

int up_multipart_head(char *out, size_t cap, const char *filename) {
    int n = snprintf(out, cap,
        "--" UP_BOUNDARY "\r\n"
        "Content-Disposition: form-data; name=\"file\"; filename=\"%s\"\r\n"
        "Content-Type: text/csv\r\n\r\n", filename);
    return (n < 0 || (size_t)n >= cap) ? -1 : n;
}

int up_multipart_tail(char *out, size_t cap) {
    int n = snprintf(out, cap, "\r\n--" UP_BOUNDARY "--\r\n");
    return (n < 0 || (size_t)n >= cap) ? -1 : n;
}

int up_basic_auth(char *out, size_t cap, const char *name, const char *token) {
    static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char raw[200];
    int rn = snprintf(raw, sizeof raw, "%s:%s", name, token);
    if (rn < 0 || (size_t)rn >= sizeof raw) return -1;
    size_t need = 6 + 4 * ((size_t)(rn + 2) / 3) + 1;
    if (need > cap) return -1;
    char *o = out;
    memcpy(o, "Basic ", 6); o += 6;
    for (int i = 0; i < rn; i += 3) {
        unsigned v = (unsigned char)raw[i] << 16;
        if (i + 1 < rn) v |= (unsigned char)raw[i + 1] << 8;
        if (i + 2 < rn) v |= (unsigned char)raw[i + 2];
        *o++ = T[v >> 18 & 63];
        *o++ = T[v >> 12 & 63];
        *o++ = i + 1 < rn ? T[v >> 6 & 63] : '=';
        *o++ = i + 2 < rn ? T[v & 63] : '=';
    }
    *o = 0;
    return (int)(o - out);
}

// Value of a JSON key, skipping the colon and blanks. NULL if the key is absent.
static const char *json_val(const char *body, const char *key) {
    char pat[32];
    snprintf(pat, sizeof pat, "\"%s\"", key);
    const char *p = body ? strstr(body, pat) : NULL;
    if (!p) return NULL;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t') p++;
    if (*p != ':') return NULL;
    p++;
    while (*p == ' ' || *p == '\t') p++;
    return p;
}
// 1 = true, 0 = false, -1 = key absent or not a boolean.
static int json_bool(const char *body, const char *key) {
    const char *v = json_val(body, key);
    if (!v) return -1;
    if (!strncmp(v, "true", 4)) return 1;
    if (!strncmp(v, "false", 5)) return 0;
    return -1;
}

up_result_t up_classify(int svc, int http, const char *body) {
    if (http == 401 || http == 403) return UP_R_AUTH;
    if (http == 413) return UP_R_TOOBIG;
    if (http == 429) return UP_R_WAIT;
    switch (svc) {
    case UP_WIGLE:
        return http == 200 && json_bool(body, "success") != 0 ? UP_R_OK : UP_R_FAIL;
    case UP_WDG:
        if ((http == 200 || http == 202) && json_bool(body, "ok") != 0) return UP_R_OK;
        if (http == 409 && body && strstr(body, "duplicate")) return UP_R_DUP;
        return UP_R_FAIL;
    case UP_WARDRIFT:
        if (http == 200) return json_bool(body, "duplicate") == 1 ? UP_R_DUP : UP_R_OK;
        return http == 202 ? UP_R_OK : UP_R_FAIL;
    }
    return UP_R_FAIL;
}

int up_retry_after(const char *body) {
    int s = 0;
    const char *v = json_val(body, "retry_after");
    if (v && (isdigit((unsigned char)*v) || *v == '"')) s = atoi(*v == '"' ? v + 1 : v);
    if (s <= 0 && body) {
        const char *w = strstr(body, "wait ");
        if (w) s = atoi(w + 5);
    }
    if (s <= 0) s = 10;
    return s > 120 ? 120 : s;
}

void up_body_message(const char *body, char *out, size_t cap) {
    if (!cap) return;
    out[0] = 0;
    const char *v = json_val(body, "message");
    if (!v || *v != '"') v = json_val(body, "error");
    if (!v || *v != '"') return;
    size_t o = 0;
    for (v++; *v && *v != '"' && o + 1 < cap; v++) {
        if (*v == '\\' && v[1]) v++;
        out[o++] = (unsigned char)*v < 0x20 ? ' ' : *v;
    }
    out[o] = 0;
}

bool up_csv_has_rows(const char *buf, size_t len) {
    int lines = 0;
    for (size_t i = 0; i < len; i++) {
        if (buf[i] != '\n') continue;
        if (++lines == 2) {
            for (i++; i < len; i++) if (buf[i] != '\r' && buf[i] != '\n') return true;
        }
    }
    return false;
}

bool up_parse_kv(char *line, const char **key, const char **val) {
    while (*line == ' ' || *line == '\t') line++;
    if ((unsigned char)line[0] == 0xEF && (unsigned char)line[1] == 0xBB && (unsigned char)line[2] == 0xBF) line += 3;
    if (!*line || *line == '#' || *line == '\r' || *line == '\n') return false;
    char *eq = strchr(line, '=');
    if (!eq) return false;
    char *ke = eq;
    while (ke > line && (ke[-1] == ' ' || ke[-1] == '\t')) ke--;
    if (ke == line) return false;
    *ke = 0;
    char *v = eq + 1;
    while (*v == ' ' || *v == '\t') v++;
    char *ve = v + strlen(v);
    while (ve > v && (ve[-1] == '\r' || ve[-1] == '\n' || ve[-1] == ' ' || ve[-1] == '\t')) ve--;
    *ve = 0;
    *key = line; *val = v;
    return true;
}

const char *up_svc_ext(int svc) {
    static const char *const ext[UP_SVC_COUNT] = { ".wigle", ".wdg", ".wardrift" };
    return svc >= 0 && svc < UP_SVC_COUNT ? ext[svc] : "";
}

int up_log_name(const char *name, int *no) {
    if (strncasecmp(name, "sigil_", 6) || !isdigit((unsigned char)name[6])) return UP_NAME_NONE;
    char *end;
    long v = strtol(name + 6, &end, 10);
    if (v <= 0 || v > 999999 || strncasecmp(end, ".csv", 4)) return UP_NAME_NONE;
    end += 4;
    *no = (int)v;
    if (!*end) return UP_NAME_LOG;
    if (!strcasecmp(end, ".node")) return UP_NAME_NODE;
    for (int svc = 0; svc < UP_SVC_COUNT; svc++) {
        size_t l = strlen(up_svc_ext(svc));
        if (strncasecmp(end, up_svc_ext(svc), l)) continue;
        if (!end[l]) return UP_NAME_SENT + svc;
        if (!strcasecmp(end + l, ".err")) return UP_NAME_ERR + svc;
    }
    return UP_NAME_NONE;
}

void up_scan_init(up_scan_t *s) { memset(s, 0, sizeof *s); }

void up_scan_feed(up_scan_t *s, const char *buf, size_t n) {
    for (size_t i = 0; i < n; i++) {
        char c = buf[i];
        if (c == '\n') {
            if (s->line >= 2 && s->len > 0) {              // the first two lines are headers
                s->cur[s->clen] = 0;
                if (s->rows++ == 0) memcpy(s->first, s->cur, sizeof s->first);
                memcpy(s->last, s->cur, sizeof s->last);
            }
            s->line++; s->field = 0; s->len = 0; s->clen = 0;
        } else if (c != '\r') {
            s->len++;
            if (c == ',') s->field++;
            else if (s->field == 3 && s->clen < (int)sizeof s->cur - 1) s->cur[s->clen++] = c;   // FirstSeen
        }
    }
}

void up_scan_end(up_scan_t *s) { s->partial = s->len > 0; }
