/* Includes Microsoft's WebView2 SDK header in C mode (COM macros). The pragma marks the SDK header as a
 * system header so its MSVC-specific pragmas and selectany IIDs do not warn under GCC. */
#ifndef DP_WV2_H
#define DP_WV2_H
#pragma GCC system_header
#ifndef COBJMACROS
#define COBJMACROS
#endif
#ifndef CINTERFACE
#define CINTERFACE
#endif
#include <windows.h>
#include "WebView2.h"
#endif
