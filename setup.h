#ifndef SETUP_H
#define SETUP_H

#include <stdint.h>
#include <velo/config.h>

#ifndef UINT32
typedef uint8_t   UINT8;
typedef uint16_t  UINT16;
typedef uint32_t  UINT32;
typedef uint64_t  UINT64;
typedef int64_t   INT64;
typedef uint64_t  UINTN;
typedef void      VOID;
#endif

void setup_init(void);
void setup_disable(void);
void setup_tick(void);
void setup_handle_key(char c);
int  setup_is_active(void);
int  load_system_config(SystemConfig *out_cfg);

#endif