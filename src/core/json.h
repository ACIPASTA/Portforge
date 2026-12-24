/* Minimal JSON: a comma-managing writer and a depth-limited parser. */
#ifndef PF_JSON_H
#define PF_JSON_H

#include "core/util.h"

/* ---- writer: appends to a pf_buf, inserts commas by itself ------------- */
void pf_json_str(pf_buf *b, const char *s);                /* quoted, escaped */
void pf_json_str_n(pf_buf *b, const char *s, size_t n);    /* invalid UTF-8 becomes U+FFFD */
void pf_json_key(pf_buf *b, const char *key);
void pf_json_obj(pf_buf *b);  /* { */
void pf_json_end_obj(pf_buf *b);
void pf_json_arr(pf_buf *b);  /* [ */
void pf_json_end_arr(pf_buf *b);
void pf_json_kv_str(pf_buf *b, const char *key, const char *val);
void pf_json_kv_int(pf_buf *b, const char *key, int64_t val);
void pf_json_kv_bool(pf_buf *b, const char *key, bool val);
void pf_json_kv_raw(pf_buf *b, const char *key, const char *raw);
void pf_json_item_str(pf_buf *b, const char *val);
void pf_json_raw(pf_buf *b, const char *raw); /* an array item that already is JSON */

/* ---- parser ------------------------------------------------------------- */
typedef enum pf_json_type { PF_J_NULL, PF_J_BOOL, PF_J_NUM, PF_J_STR, PF_J_ARR, PF_J_OBJ } pf_json_type;

typedef struct pf_json {
    pf_json_type type;
    char *key;          /* set for object members */
    char *str;          /* PF_J_STR, or the literal text of a number */
    bool boolean;
    struct pf_json *child, *next;
} pf_json;

pf_json *pf_json_parse(const char *text, size_t len);
void pf_json_free(pf_json *j);
const pf_json *pf_json_get(const pf_json *obj, const char *key);
/* Return the fallback when the member is missing or has another type. */
const char *pf_json_get_str(const pf_json *obj, const char *key, const char *fallback);
bool pf_json_get_bool(const pf_json *obj, const char *key, bool fallback);
int64_t pf_json_get_int(const pf_json *obj, const char *key, int64_t fallback);

#endif
