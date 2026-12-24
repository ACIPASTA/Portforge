/* Control panel files, compiled in by cmake/EmbedPanel.cmake. */
#ifndef PF_ASSETS_H
#define PF_ASSETS_H

typedef struct pf_asset {
    const char *path; /* "/index.html" */
    const unsigned char *data;
    unsigned size;
} pf_asset;

extern const pf_asset pf_panel_assets[]; /* ends with path == 0 */

#endif
