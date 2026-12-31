// Linux and VM host helpers.
#pragma once
#include "server.h"

int show_qr(void);
// All strings must live for the life of the process. Portal callbacks may set
// the initial state before the socket has finished starting.
void host_start(const ServerConfig *config, const char *mode, const char *discovery, bool external_publisher);
// Replace the current process with the Avahi publisher. Returns on error.
int host_publish(const char *name, int port, const char *listen);
typedef enum { HOST_OFF, HOST_READY, HOST_RESTORING } HostPermission;
void host_state(const char *state, HostPermission permission);
