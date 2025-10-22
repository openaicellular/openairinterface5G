#pragma once
#include <stdint.h>

typedef struct {
  int enabled;
  int min_mcs;
  int max_mcs;

  float bler_lower;
  float bler_upper;
  int   min_sched_samples;
  int   step_up;
  int   step_down;

  int   log_mode;
  float target_bler;
  float N_gain;
  int   smax;

  uint32_t epoch;
} mcs_policy_t;

void         policy_init_defaults(void);
mcs_policy_t policy_get(void);
void         policy_set(const mcs_policy_t *p);
void         policy_set_from_json(const char *json, int len);
