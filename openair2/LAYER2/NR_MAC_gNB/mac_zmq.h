#pragma once
#include <zmq.h>
#include <stdbool.h>

typedef struct {
  void  *context;
  void  *pub;       // gNB -> xApps
  void  *sub;       // xApps -> gNB
  bool   enabled;
} nrmac_zmq_t;

extern nrmac_zmq_t nrmac_zmq;

bool  nrmac_zmq_init(const char *pub_bind, const char *sub_bind);
void  nrmac_zmq_close(void);
void  nrmac_zmq_publish(const char *json, size_t len);
bool  nrmac_zmq_poll_cmd(char *buf, size_t buflen);
