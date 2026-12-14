#include "upload_db.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"

static const char *const SVC[UP_SVC_COUNT] = { "wigle", "wdg", "wardrift" };

static void copy(char *dst, size_t cap, const char *src) {
    size_t i = 0;
    for (; src && src[i] && i + 1 < cap; i++) dst[i] = src[i];
    dst[i] = 0;
}

void updb_free(updb_t *db) { free(db->f); db->f = NULL; db->n = db->cap = 0; }

updb_file_t *updb_get(updb_t *db, int no, bool create) {
    for (int i = 0; i < db->n; i++) if (db->f[i].no == no) return &db->f[i];
    if (!create) return NULL;
    if (db->n == db->cap) {
        int cap = db->cap ? db->cap * 2 : 32;
        updb_file_t *f = realloc(db->f, (size_t)cap * sizeof *f);
        if (!f) return NULL;
        db->f = f; db->cap = cap;
    }
    int i = db->n;                                      // kept ascending by number
    while (i > 0 && db->f[i - 1].no > no) i--;
    memmove(&db->f[i + 1], &db->f[i], (size_t)(db->n - i) * sizeof *db->f);
    memset(&db->f[i], 0, sizeof *db->f);
    db->f[i].no = no;
    db->n++;
    return &db->f[i];
}

void updb_remove(updb_t *db, int no) {
    for (int i = 0; i < db->n; i++) {
        if (db->f[i].no != no) continue;
        memmove(&db->f[i], &db->f[i + 1], (size_t)(db->n - i - 1) * sizeof *db->f);
        db->n--;
        return;
    }
}

bool updb_set(updb_t *db, int no, int svc, bool ok, const char *when, const char *result, int http, const char *msg) {
    if (svc < 0 || svc >= UP_SVC_COUNT) return false;
    updb_file_t *f = updb_get(db, no, true);
    if (!f) return false;
    updb_svc_t *s = &f->svc[svc];
    memset(s, 0, sizeof *s);
    s->state = ok ? UPDB_SENT : UPDB_FAILED;
    copy(s->when, sizeof s->when, when);
    if (!ok) {
        copy(s->result, sizeof s->result, result);
        copy(s->msg, sizeof s->msg, msg);
        s->http = (int16_t)http;
    }
    return true;
}

bool updb_parse(updb_t *db, const char *json) {
    cJSON *root = cJSON_Parse(json);
    cJSON *files = cJSON_GetObjectItemCaseSensitive(root, "files");
    if (!cJSON_IsObject(files)) { cJSON_Delete(root); return false; }
    updb_t nd = {0};
    bool ok = true;
    for (cJSON *e = files->child; e && ok; e = e->next) {
        int no;
        char tail;
        if (!e->string || sscanf(e->string, "sigil_%d.csv%c", &no, &tail) != 1 || !cJSON_IsObject(e)) continue;
        for (int s = 0; s < UP_SVC_COUNT; s++) {
            cJSON *v = cJSON_GetObjectItemCaseSensitive(e, SVC[s]);
            if (!cJSON_IsObject(v)) continue;
            cJSON *up = cJSON_GetObjectItemCaseSensitive(v, "uploaded");
            cJSON *fail = cJSON_GetObjectItemCaseSensitive(v, "failed");
            if (cJSON_IsString(up))
                ok = updb_set(&nd, no, s, true, up->valuestring, NULL, 0, NULL);
            else if (cJSON_IsString(fail)) {
                cJSON *h = cJSON_GetObjectItemCaseSensitive(v, "http");
                cJSON *m = cJSON_GetObjectItemCaseSensitive(v, "msg");
                cJSON *w = cJSON_GetObjectItemCaseSensitive(v, "when");
                ok = updb_set(&nd, no, s, false, cJSON_IsString(w) ? w->valuestring : "", fail->valuestring,
                              cJSON_IsNumber(h) ? h->valueint : 0, cJSON_IsString(m) ? m->valuestring : "");
            }
        }
    }
    cJSON_Delete(root);
    if (!ok) { updb_free(&nd); return false; }
    updb_free(db);
    *db = nd;
    return true;
}

char *updb_dump(const updb_t *db) {
    // Written by hand so the file has one log per line: easy to read and to edit on a laptop.
    size_t cap = 64 + (size_t)db->n * (40 + UP_SVC_COUNT * 2 * (40 + sizeof(updb_svc_t)));
    char *out = malloc(cap);
    if (!out) return NULL;
    size_t o = (size_t)snprintf(out, cap, "{\"version\":1,\"files\":{");
    bool first = true;
    for (int i = 0; i < db->n; i++) {
        const updb_file_t *f = &db->f[i];
        bool any = false;
        for (int s = 0; s < UP_SVC_COUNT; s++) any |= f->svc[s].state != UPDB_NONE;
        if (!any) continue;
        o += (size_t)snprintf(out + o, cap - o, "%s\n\"sigil_%04d.csv\":{", first ? "" : ",", (int)f->no);
        first = false;
        bool fs = true;
        for (int s = 0; s < UP_SVC_COUNT; s++) {
            const updb_svc_t *v = &f->svc[s];
            if (v->state == UPDB_NONE) continue;
            cJSON *j = cJSON_CreateObject();
            if (!j) { free(out); return NULL; }
            if (v->state == UPDB_SENT) cJSON_AddStringToObject(j, "uploaded", v->when);
            else {
                cJSON_AddStringToObject(j, "failed", v->result);
                cJSON_AddNumberToObject(j, "http", v->http);
                cJSON_AddStringToObject(j, "msg", v->msg);
                cJSON_AddStringToObject(j, "when", v->when);
            }
            char *t = cJSON_PrintUnformatted(j);    // escapes whatever a service put in msg
            cJSON_Delete(j);
            if (!t) { free(out); return NULL; }
            size_t need = strlen(t) + 32;
            if (o + need >= cap) {
                char *b = realloc(out, cap = cap * 2 + need);
                if (!b) { cJSON_free(t); free(out); return NULL; }
                out = b;
            }
            o += (size_t)snprintf(out + o, cap - o, "%s\"%s\":%s", fs ? "" : ",", SVC[s], t);
            fs = false;
            cJSON_free(t);
        }
        if (o + 8 >= cap) { char *b = realloc(out, cap *= 2); if (!b) { free(out); return NULL; } out = b; }
        o += (size_t)snprintf(out + o, cap - o, "}");
    }
    if (o + 8 >= cap) { char *b = realloc(out, cap + 8); if (!b) { free(out); return NULL; } out = b; cap += 8; }
    snprintf(out + o, cap - o, "\n}}\n");
    return out;
}
