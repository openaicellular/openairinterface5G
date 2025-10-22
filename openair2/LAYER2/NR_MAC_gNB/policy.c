#include "policy.h"
#include <pthread.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>

static mcs_policy_t G_CELL_POLICY = {
    .enabled = 0, .min_mcs = 0, .max_mcs = 27,

    .bler_lower = 0.08f,
    .bler_upper = 0.12f,
    .min_sched_samples = 4,
    .step_up = 1,
    .step_down = 1,

    .log_mode = 0,
    .target_bler = 0.10f,
    .N_gain = 4.0f,
    .smax = 3,

    .epoch = 0
  };

static pthread_mutex_t G_POLICY_MTX = PTHREAD_MUTEX_INITIALIZER;

static void clamp_policy(mcs_policy_t *p)
{
  // bounds
  if (p->min_mcs < 0)
    p->min_mcs = 0;
  if (p->max_mcs > 27)
    p->max_mcs = 27;
  if (p->max_mcs < p->min_mcs)
    p->max_mcs = p->min_mcs;

  // threshold controller
  if (p->bler_lower < 0.0f)
    p->bler_lower = 0.0f;
  if (p->bler_upper > 0.3f)
    p->bler_upper = 0.3f;
  if (p->bler_upper <= p->bler_lower)
    p->bler_upper = p->bler_lower + 0.01f;
  if (p->min_sched_samples < 0)
    p->min_sched_samples = 0;
  if (p->step_up < 1)
    p->step_up = 1;
  if (p->step_down < 1)
    p->step_down = 1;

  // log controller
  if (p->log_mode != 0 && p->log_mode != 1)
    p->log_mode = 0;
  if (p->target_bler < 1e-6f)
    p->target_bler = 1e-6f; // avoid ln(0)
  if (p->target_bler > 0.5f)
    p->target_bler = 0.5f;
  if (p->N_gain < 0.0f)
    p->N_gain = 0.0f;
  if (p->smax < 0)
    p->smax = 0;
  if (p->smax > 8)
    p->smax = 8;
}

void policy_init_defaults(void)
{
  pthread_mutex_lock(&G_POLICY_MTX);
  pthread_mutex_unlock(&G_POLICY_MTX);
}

mcs_policy_t policy_get(void)
{
  pthread_mutex_lock(&G_POLICY_MTX);
  mcs_policy_t snap = G_CELL_POLICY;
  pthread_mutex_unlock(&G_POLICY_MTX);
  return snap;
}

void policy_set(const mcs_policy_t *p_in)
{
  mcs_policy_t p = *p_in;
  clamp_policy(&p);
  pthread_mutex_lock(&G_POLICY_MTX);
  G_CELL_POLICY = p;
  pthread_mutex_unlock(&G_POLICY_MTX);
}

static const char *find_key(const char *s, const char *key)
{
  size_t klen = strlen(key);
  const char *p = s;
  while ((p = strstr(p, key)))
  {
    char before = (p == s) ? ' ' : p[-1];
    char after = p[klen];
    if ((before == '"' || before == ' ' || before == '{' || before == ',' || before == '\n') &&
        (after == '"' || after == ':' || after == '=' || after == ' '))
      return p + klen;
    p += klen;
  }
  return NULL;
}
static int parse_int_field(const char *text, const char *key, int *out)
{
  const char *p = find_key(text, key);
  if (!p)
    return 0;
  while (*p && (*p == '"' || *p == ':' || *p == '=' || isspace((unsigned char)*p)))
    p++;
  char *end = NULL;
  long v = strtol(p, &end, 10);
  if (end == p)
    return 0;
  *out = (int)v;
  return 1;
}
static int parse_float_field(const char *text, const char *key, float *out)
{
  const char *p = find_key(text, key);
  if (!p)
    return 0;
  while (*p && (*p == '"' || *p == ':' || *p == '=' || isspace((unsigned char)*p)))
    p++;
  char *end = NULL;
  double v = strtod(p, &end);
  if (end == p)
    return 0;
  *out = (float)v;
  return 1;
}

void policy_set_from_json(const char *json, int len)
{
  (void)len;

  pthread_mutex_lock(&G_POLICY_MTX);
  mcs_policy_t cur = G_CELL_POLICY;
  mcs_policy_t p = cur;

  const char *body = json;
  const char *pol_pos = strstr(json, "\"policy\"");
  char tmpbuf[4096];
  if (pol_pos)
  {
    const char *brace = strchr(pol_pos, '{');
    if (brace)
    {
      int depth = 0;
      const char *q = brace;
      do
      {
        if (*q == '{')
          depth++;
        else if (*q == '}')
          depth--;
        q++;
      } while (*q && depth > 0);
      size_t n = (size_t)(q - brace);
      if (n >= sizeof(tmpbuf))
        n = sizeof(tmpbuf) - 1;
      memcpy(tmpbuf, brace, n);
      tmpbuf[n] = '\0';
      body = tmpbuf;
    }
  }

  (void)parse_int_field(body, "enabled", &p.enabled);
  (void)parse_int_field(body, "min_mcs", &p.min_mcs);
  (void)parse_int_field(body, "max_mcs", &p.max_mcs);
  (void)parse_float_field(body, "bler_lower", &p.bler_lower);
  (void)parse_float_field(body, "bler_upper", &p.bler_upper);
  (void)parse_int_field(body, "min_sched_samples", &p.min_sched_samples);
  (void)parse_int_field(body, "step_up", &p.step_up);
  (void)parse_int_field(body, "step_down", &p.step_down);

  (void)parse_int_field(body, "log_mode", &p.log_mode);
  (void)parse_float_field(body, "target_bler", &p.target_bler);
  (void)parse_float_field(body, "N_gain", &p.N_gain);
  (void)parse_int_field(body, "smax", &p.smax);

  p.epoch = cur.epoch + 1;

  clamp_policy(&p);
  G_CELL_POLICY = p;
  pthread_mutex_unlock(&G_POLICY_MTX);

  if (p.enabled)
  {
    if (p.log_mode == 1)
    {
      // Log mode
      printf("[MCS_POLICY] applied: log-mode enabled min=%d max=%d "
             "target=%.3f N=%.2f smax=%d epoch=%u\n",
             p.min_mcs, p.max_mcs,
             p.target_bler, p.N_gain, p.smax,
             p.epoch);
    }
    else
    {
      // Threshold mode
      printf("[MCS_POLICY] applied: threshold-mode enabled min=%d max=%d "
             "lower=%.3f upper=%.3f step+%d step-%d epoch=%u\n",
             p.min_mcs, p.max_mcs,
             p.bler_lower, p.bler_upper,
             p.step_up, p.step_down,
             p.epoch);
    }
  }
  else
  {
    // Legacy (OAI default)
    printf("[MCS_POLICY] applied: legacy mode (OAI default) epoch=%u\n",
           p.epoch);
  }
}
