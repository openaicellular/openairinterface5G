#include "mac_zmq.h"
#include "log.h"
#include <string.h>
#include <zmq.h>
#include <errno.h>

nrmac_zmq_t nrmac_zmq = {0};

bool nrmac_zmq_init(const char *pub_bind, const char *sub_bind)
{
    nrmac_zmq.context = zmq_ctx_new();
    if (!nrmac_zmq.context)
    {
        LOG_E(NR_MAC, "zmq_ctx_new: %s\n", zmq_strerror(errno));
        return false;
    }

    nrmac_zmq.pub = zmq_socket(nrmac_zmq.context, ZMQ_PUB);
    if (!nrmac_zmq.pub)
        goto fail;

    if (zmq_bind(nrmac_zmq.pub, pub_bind) != 0)
        goto fail;
    
    if (sub_bind && *sub_bind)
    {
        nrmac_zmq.sub = zmq_socket(nrmac_zmq.context, ZMQ_SUB);
        if (!nrmac_zmq.sub)
            goto fail;
        
        if (zmq_bind(nrmac_zmq.sub, sub_bind) != 0)
            goto fail;
        zmq_setsockopt(nrmac_zmq.sub, ZMQ_SUBSCRIBE, "", 0); /* subscribe to all */
    }

    nrmac_zmq.enabled = true;
    LOG_I(NR_MAC, "ZMQ telemetry PUB on %s  SUB on %s\n",
          pub_bind, sub_bind ? sub_bind : "(disabled)");
    return true;
fail:
    LOG_E(NR_MAC, "ZMQ init failed: %s\n", zmq_strerror(errno));
    nrmac_zmq_close();
    return false;
}

void nrmac_zmq_close(void)
{
    if (nrmac_zmq.pub)
        zmq_close(nrmac_zmq.pub);
    if (nrmac_zmq.sub)
        zmq_close(nrmac_zmq.sub);
    if (nrmac_zmq.context)
        zmq_ctx_term(nrmac_zmq.context);
    memset(&nrmac_zmq, 0, sizeof(nrmac_zmq));
}

void nrmac_zmq_publish(const char *json, size_t len)
{
    if (!nrmac_zmq.enabled)
        return;
    zmq_send(nrmac_zmq.pub, json, len, ZMQ_DONTWAIT);
}

bool nrmac_zmq_poll_cmd(char *buf, size_t buflen)
{
    if (!nrmac_zmq.sub)
        return false;
    zmq_msg_t msg;
    zmq_msg_init(&msg);
    int rc = zmq_msg_recv(&msg, nrmac_zmq.sub, ZMQ_DONTWAIT);
    if (rc == -1)
    {
        zmq_msg_close(&msg);
        return false;
    }
    size_t n = rc < (int)buflen ? rc : buflen - 1;
    memcpy(buf, zmq_msg_data(&msg), n);
    buf[n] = '\0';
    zmq_msg_close(&msg);
    return true;
}
