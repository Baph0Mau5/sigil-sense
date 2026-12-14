// Upload receipts: which service has which log file, or how the last attempt failed.
// Kept in memory and stored as one file, sigil/uploads.json, replacing the per-file marker
// files (sigil_NNNN.csv.wigle, .wdg, .wardrift and their .err twins) used before 2026-11-22:
//   {"version":1,"files":{
//     "sigil_0025.csv":{"wigle":{"uploaded":"2026-11-23 05:03:50"},
//                       "wdg":{"failed":"too_big","http":413,"msg":"...","when":"..."}}}}
// Pure C plus cJSON, so it is unit tested on the host; the caller does file I/O and locking.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "upload_fmt.h"            // UP_SVC_COUNT, up_svc_ext

enum { UPDB_NONE = 0, UPDB_SENT, UPDB_FAILED };

typedef struct {
    uint8_t state;                 // UPDB_*
    int16_t http;                  // failed: HTTP status (0 = no reply)
    char when[20];                 // UTC "YYYY-MM-DD HH:MM:SS" of the upload or attempt, may be ""
    char result[14];               // failed: bad_key, too_big, failed, rate_limited
    char msg[100];                 // failed: what the service or the connection said
} updb_svc_t;

typedef struct { int32_t no; updb_svc_t svc[UP_SVC_COUNT]; } updb_file_t;

typedef struct { updb_file_t *f; int n, cap; } updb_t;

void updb_free(updb_t *db);
// The entry for log number no; with create, a blank one is added if missing (NULL if out of memory).
updb_file_t *updb_get(updb_t *db, int no, bool create);
void updb_remove(updb_t *db, int no);
// Records one result. A success clears any earlier failure for that service.
bool updb_set(updb_t *db, int no, int svc, bool ok, const char *when, const char *result, int http, const char *msg);
// Replaces the contents with what json says; false (contents unchanged) if it is not ours.
bool updb_parse(updb_t *db, const char *json);
// The whole table as JSON (malloc'd, caller frees), NULL if out of memory.
char *updb_dump(const updb_t *db);
