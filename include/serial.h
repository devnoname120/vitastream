#ifndef SERIAL_H
#define SERIAL_H

#include <psp2kern/udcd.h>

/* A CDC ACM port next to the video and audio, for other plugins to use. */
void serial_init(SceUdcdEndpoint *out, SceUdcdEndpoint *in);
void serial_attach(void);
void serial_detach(void);
int serial_process_request(const SceUdcdEP0DeviceRequest *req);

/* Exports. The caller owns its requests and must not modify the endpoints. */
int vitastreamSerialGetEndpoints(SceUdcdEndpoint **out, SceUdcdEndpoint **in);
int vitastreamSerialIsConnected(void);

#endif
