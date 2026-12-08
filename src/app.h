/* Shared declarations of the Delta PDF host. */
#ifndef DPDF_APP_H
#define DPDF_APP_H
#include "wv2.h"
#include <stdint.h>
#include <wchar.h>
#include "json.h"

#define DP_PATH 1040
#define DP_VERSION_TEXT "1.0.0"
#define DP_WINDOW_CLASS L"DeltaPDFWindow"

typedef struct {
    wchar_t state_dir[DP_PATH];
    wchar_t selftest_out[DP_PATH];
    wchar_t selftest_save[DP_PATH];  /* self-test only: where the host saves the exported PDF, without a dialog */
    int selftest;
    wchar_t *open_paths;             /* absolute paths from the command line, '\n' separated, heap, or NULL */
} AppConfig;

/* main.c */
void dp_log(const char *format, ...);
void dp_set_log(const wchar_t *path);

/* host.c */
int host_run(HINSTANCE instance, int show, AppConfig *config);
void host_join(wchar_t *out, const wchar_t *base, const wchar_t *name);
void host_make_directories(const wchar_t *path);
#endif
