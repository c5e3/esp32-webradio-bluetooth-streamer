// =============================================================================
//  Web configuration panel: one page + JSON API, identical in client mode and
//  in setup (access point) mode. In setup mode unknown URLs redirect to the
//  page so phones open it as a captive portal.
// =============================================================================
#pragma once

#include <WebServer.h>

// requireAuth=false skips the panel password (BOOT button recovery).
void webUiBegin(WebServer& server, bool requireAuth);
