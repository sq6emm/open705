/* open705 tools/ref/hfdl: a minimal stand-in for the libacars headers (libacars is not packaged in Debian / Ubuntu and was
 * not fetched).  Only the type names that dumphfdl's DSP sources (hfdl.c, block.c, fft*.c, fastddc.c, input-*.c) see through
 * util.h / statsd.h / globals.h; no libacars function is called by the harness. */
#pragma once
#include <stdint.h>
#include <stdbool.h>
typedef struct la_proto_node la_proto_node;
typedef struct la_type_descriptor la_type_descriptor;
typedef enum { LA_MSG_DIR_UNKNOWN = 0, LA_MSG_DIR_GND2AIR, LA_MSG_DIR_AIR2GND } la_msg_dir;
