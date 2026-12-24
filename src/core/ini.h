/* INI documents that keep comments and order, so edits made from the panel do
 * not destroy what the user wrote by hand. */
#ifndef PF_INI_H
#define PF_INI_H

#include "core/util.h"

typedef struct pf_ini_line {
    char *section; /* section this line belongs to, "" before the first one */
    char *key;     /* NULL for comments, blank lines and section headers */
    char *value;
    char *raw;     /* text as written; NULL once the value was changed */
    bool header;
    int number;
} pf_ini_line;

typedef struct pf_ini {
    pf_ini_line *lines;
    size_t count, cap;
} pf_ini;

/* On failure err names the line. */
bool pf_ini_parse(pf_ini *ini, const char *text, size_t len, char *err, size_t err_len);
void pf_ini_free(pf_ini *ini);
const char *pf_ini_get(const pf_ini *ini, const char *section, const char *key);
/* Creates the section and key when missing. Rejects values with line breaks. */
bool pf_ini_set(pf_ini *ini, const char *section, const char *key, const char *value);
bool pf_ini_remove_section(pf_ini *ini, const char *section);
bool pf_ini_has_section(const pf_ini *ini, const char *section);
bool pf_ini_write(const pf_ini *ini, pf_buf *out);

#endif
