/*
 * Licensed to the OpenAirInterface (OAI) Software Alliance under one or more
 * contributor license agreements.  See the NOTICE file distributed with
 * this work for additional information regarding copyright ownership.
 * The OpenAirInterface Software Alliance licenses this file to You under
 * the OAI Public License, Version 1.1  (the "License"); you may not use this file
 * except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.openairinterface.org/?page_id=698
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 *-------------------------------------------------------------------------------
 * For more information about the OpenAirInterface (OAI) Software Alliance:
 *      contact@openairinterface.org
 */

/*! \file main.c
 * \brief top init of Layer 2
 * \author  Navid Nikaein and Raymond Knopp, WEI-TAI CHEN
 * \date 2010 - 2014, 2018
 * \version 1.0
 * \company Eurecom, NTUST
 * \email: navid.nikaein@eurecom.fr, kroempa@gmail.com
 * @ingroup _mac
 */

#include <errno.h>
#include <inttypes.h>
#include <pthread.h>
#include <sched.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include "NR_DRB-ToAddMod.h"
#include "NR_DRB-ToAddModList.h"
#include "NR_MAC_COMMON/nr_mac.h"
#include "NR_MAC_COMMON/nr_mac_common.h"
#include "NR_MAC_gNB/mac_proto.h"
#include "NR_MAC_gNB/mac_rrc_ul.h"
#include "NR_MAC_gNB/nr_mac_gNB.h"
#include "NR_PHY_INTERFACE/NR_IF_Module.h"
#include "NR_RLC-BearerConfig.h"
#include "NR_RadioBearerConfig.h"
#include "NR_ServingCellConfig.h"
#include "NR_ServingCellConfigCommon.h"
#include "NR_TAG.h"
#include "assertions.h"
#include "common/ngran_types.h"
#include "common/ran_context.h"
#include "common/utils/T/T.h"
#include "executables/softmodem-common.h"
#include "linear_alloc.h"
#include "nr_pdcp/nr_pdcp_entity.h"
#include "nr_pdcp/nr_pdcp_oai_api.h"
#include "nr_rlc/nr_rlc_oai_api.h"
#include "openair2/F1AP/f1ap_ids.h"
#include "openair2/F1AP/lib/f1ap_interface_management.h"
#include "seq_arr.h"
#include "system.h"
#include "time_meas.h"
#include "utils.h"

#include "mac_zmq.h"
#include "policy.h"

#define MACSTATSSTRLEN 36256

#define GNB_RESULTS_DIR "/home/hume-users/jcsloop/workspace/results"

// CSV Logging
static FILE *g_gnb_csv = NULL;
static int g_gnb_csv_header_written = 0;
static char g_gnb_csv_path[1024] = {0};

static inline uint64_t epoch_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
static inline uint64_t mono_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void gnb_csv_set_path(void)
{
    if (g_gnb_csv_path[0] != '\0')
        return;
    const char *dir = GNB_RESULTS_DIR;
    size_t n = strlen(dir);
    if (n > 0 && dir[n - 1] == '/')
        snprintf(g_gnb_csv_path, sizeof(g_gnb_csv_path), "%sgnb_mac_stats.csv", dir);
    else
        snprintf(g_gnb_csv_path, sizeof(g_gnb_csv_path), "%s/gnb_mac_stats.csv", dir);
}

static void gnb_csv_open_if_needed(void)
{
    if (g_gnb_csv)
        return;
    gnb_csv_set_path();
    g_gnb_csv = fopen(g_gnb_csv_path, "a");
    if (!g_gnb_csv)
    {
        LOG_W(NR_MAC, "Cannot open %s: %d %s\n", g_gnb_csv_path, errno, strerror(errno));
        return;
    }
    setvbuf(g_gnb_csv, NULL, _IOLBF, 0);
    LOG_I(NR_MAC, "gNB CSV: writing to %s\n", g_gnb_csv_path);
}

static void gnb_csv_write_header_if_needed(void)
{
    if (!g_gnb_csv || g_gnb_csv_header_written)
        return;

    fprintf(g_gnb_csv,
            "run_id,rnti,epoch_ns,mono_ns,ul_bler,dl_bler,ul_mcs,dl_mcs,pusch_snr_db,"
            "dt_s,dl_bytes,ul_bytes,dl_raw_mbps,ul_raw_mbps,dl_goodput,ul_goodput\n");
    g_gnb_csv_header_written = 1;
}

void *nrmac_stats_thread(void *arg)
{
    gNB_MAC_INST *gNB = (gNB_MAC_INST *)arg;

    char output[MACSTATSSTRLEN] = {0};
    const char *end = output + MACSTATSSTRLEN;
    FILE *file = fopen("nrMAC_stats.log", "w");
    if (!file)
    {
        LOG_W(NR_MAC, "Cannot open nrMAC_stats.log: %d, %s\n", errno, strerror(errno));
        return NULL;
    }

    gnb_csv_open_if_needed();
    gnb_csv_write_header_if_needed();

    typedef struct
    {
        rnti_t rnti;
        double dl_bler, ul_bler;
        unsigned dl_mcs, ul_mcs;
        double snr_db;

        double dt_s;
        uint64_t dl_delta_bytes, ul_delta_bytes;
        double dl_raw_mbps, ul_raw_mbps;
        double dl_goodput_mbps, ul_goodput_mbps;
    } ue_metrics_t;

    typedef struct
    {
        uint64_t dl_prev_bytes;
        uint64_t ul_prev_bytes;
        uint64_t t_prev_ns;
        int initialized;
    } ue_state_t;

    static ue_state_t ue_states[65536];

    uint32_t tick = 0;

    while (oai_exit == 0)
    {
        // Snapshot
        ue_metrics_t snap[sizeofArray(gNB->UE_info.connected_ue_list)];
        int n_snap = 0;

        uint64_t now_ns = mono_ns();

        NR_SCHED_LOCK(&gNB->sched_lock);
        NR_SCHED_LOCK(&gNB->UE_info.mutex);

        UE_iterator(gNB->UE_info.connected_ue_list, UE)
        {
            NR_UE_sched_ctrl_t *sc = &UE->UE_sched_ctrl;
            NR_mac_stats_t *st = &UE->mac_stats;
            ue_state_t *ust = &ue_states[UE->rnti];

            if (!ust->initialized)
            {
                ust->dl_prev_bytes = st->dl.total_bytes;
                ust->ul_prev_bytes = st->ul.total_bytes;
                ust->t_prev_ns = now_ns;
                ust->initialized = 1;
                continue;
            }

            uint64_t dl_now = st->dl.total_bytes;
            uint64_t ul_now = st->ul.total_bytes;

            uint64_t dl_delta = (dl_now >= ust->dl_prev_bytes) ? (dl_now - ust->dl_prev_bytes) : 0;
            uint64_t ul_delta = (ul_now >= ust->ul_prev_bytes) ? (ul_now - ust->ul_prev_bytes) : 0;

            double dt = (double)(now_ns - ust->t_prev_ns) / 1e9;
            if (dt <= 0.0) { dt = 1.0; }

            ust->dl_prev_bytes = dl_now;
            ust->ul_prev_bytes = ul_now;
            ust->t_prev_ns = now_ns;

            // Raw MAC rates (Mbps)
            double dl_raw = (dl_delta * 8.0) / (dt * 1e6);
            double ul_raw = (ul_delta * 8.0) / (dt * 1e6);

            // Clamp BLER
            double dl_bler = sc->dl_bler_stats.bler;
            double ul_bler = sc->ul_bler_stats.bler;
            if (dl_bler < 0.0) { dl_bler = 0.0; }
            if (dl_bler > 1.0) { dl_bler = 1.0; }
            if (ul_bler < 0.0) { ul_bler = 0.0; }
            if (ul_bler > 1.0) { ul_bler = 1.0; }

            // approximate goodput
            double dl_goodput = dl_raw * (1.0 - dl_bler);
            double ul_goodput = ul_raw * (1.0 - ul_bler);

            snap[n_snap++] = (ue_metrics_t) {
                .rnti = UE->rnti,
                .dl_bler = dl_bler,
                .ul_bler = ul_bler,
                .dl_mcs = (unsigned)sc->dl_bler_stats.mcs,
                .ul_mcs = (unsigned)sc->ul_bler_stats.mcs,
                .snr_db = sc->pusch_snrx10 / 10.0,
                .dt_s = dt,
                .dl_delta_bytes = dl_delta,
                .ul_delta_bytes = ul_delta,
                .dl_raw_mbps = dl_raw,
                .ul_raw_mbps = ul_raw,
                .dl_goodput_mbps = dl_goodput,
                .ul_goodput_mbps = ul_goodput};
        }

        NR_SCHED_UNLOCK(&gNB->UE_info.mutex);
        char *p = output;
        p += dump_mac_stats(gNB, p, end - p, false);
        NR_SCHED_UNLOCK(&gNB->sched_lock);

        // Normal OAI Logs
        if (tick % 10 == 0) {
            p += snprintf(p, end - p, "\n");
            p += print_meas_log(&gNB->gNB_scheduler, "gNB_scheduler", NULL, NULL, p, end - p);
            p += print_meas_log(&gNB->rx_ulsch_sdu, "rx_ulsch_sdu", NULL, NULL, p, end - p);
            p += print_meas_log(&gNB->schedule_dlsch, "dlsch scheduler", NULL, NULL, p, end - p);
            p += print_meas_log(&gNB->schedule_ulsch, "ulsch scheduler", NULL, NULL, p, end - p);
            p += print_meas_log(&gNB->schedule_ra, "RA scheduler", NULL, NULL, p, end - p);
            p += print_meas_log(&gNB->rlc_data_req, "rlc_data_req", NULL, NULL, p, end - p);
            p += print_meas_log(&gNB->nr_srs_ri_computation_timer, "UL-RI computation time", NULL, NULL, p, end - p);
            p += print_meas_log(&gNB->nr_srs_tpmi_computation_timer, "UL-TPMI computation time", NULL, NULL, p, end - p);

            fwrite(output, p - output, 1, file);
            fflush(file);
            fseek(file, 0, SEEK_SET);
        }

        // ZMQ
        if (nrmac_zmq.enabled)
        {
            for (int i = 0; i < n_snap; ++i)
            {
                char json[512];
                int len = snprintf(json, sizeof json,
                                   "{\"rnti\":%u,\"dl_bler\":%.6f,\"ul_bler\":%.6f,"
                                   "\"dl_mcs\":%u,\"ul_mcs\":%u,\"snr\":%.1f,"
                                   "\"dt_s\":%.6f,\"dl_bytes\":%llu,\"ul_bytes\":%llu,"
                                   "\"dl_raw_mbps\":%.6f,\"ul_raw_mbps\":%.6f,"
                                   "\"dl_goodput_mbps\":%.6f,\"ul_goodput_mbps\":%.6f}",
                                   (unsigned)snap[i].rnti,
                                   snap[i].dl_bler, snap[i].ul_bler,
                                   snap[i].dl_mcs, snap[i].ul_mcs,
                                   snap[i].snr_db,
                                   snap[i].dt_s,
                                   (unsigned long long)snap[i].dl_delta_bytes,
                                   (unsigned long long)snap[i].ul_delta_bytes,
                                   snap[i].dl_raw_mbps, snap[i].ul_raw_mbps,
                                   snap[i].dl_goodput_mbps, snap[i].ul_goodput_mbps);
                nrmac_zmq_publish(json, (size_t)len);
            }
        }

        // CSV Logging
        if (g_gnb_csv)
        {
            uint64_t e_ns = epoch_ns();
            uint64_t m_ns = now_ns;
            const char *run_id = getenv("RUN_ID") ? getenv("RUN_ID") : "run0";

            for (int i = 0; i < n_snap; ++i)
            {
                fprintf(g_gnb_csv,
                        "%s,%u,%llu,%llu,%.6f,%.6f,%u,%u,%.1f,"
                        "%.6f,%llu,%llu,%.6f,%.6f,%.6f,%.6f\n",
                        run_id,
                        (unsigned)snap[i].rnti,
                        (unsigned long long)e_ns,
                        (unsigned long long)m_ns,
                        snap[i].ul_bler,
                        snap[i].dl_bler,
                        snap[i].ul_mcs,
                        snap[i].dl_mcs,
                        snap[i].snr_db,
                        snap[i].dt_s,
                        (unsigned long long)snap[i].dl_delta_bytes,
                        (unsigned long long)snap[i].ul_delta_bytes,
                        snap[i].dl_raw_mbps,
                        snap[i].ul_raw_mbps,
                        snap[i].dl_goodput_mbps,
                        snap[i].ul_goodput_mbps);
            }
            fflush(g_gnb_csv);
        }

        // ZMQ
        char cmd[4096];
        char last_cmd[4096];
        int  updated = 0;

        while (nrmac_zmq_poll_cmd(cmd, sizeof(cmd))) {
            strncpy(last_cmd, cmd, sizeof(last_cmd)-1);
            last_cmd[sizeof(last_cmd)-1] = '\0';
            updated = 1;
        }
        if (updated) {
            policy_set_from_json(last_cmd, (int)strlen(last_cmd));
        }

        // Timing
        usleep(100000); // 100 ms
        tick++;
    }

    fclose(file);
    return NULL;
}

void clear_mac_stats(gNB_MAC_INST *gNB)
{
    UE_iterator(gNB->UE_info.connected_ue_list, UE)
    {
        memset(&UE->mac_stats, 0, sizeof(UE->mac_stats));
    }
}

size_t dump_mac_stats(gNB_MAC_INST *gNB, char *output, size_t strlen, bool reset_rsrp)
{
    const char *begin = output;
    const char *end = output + strlen;

    // Assumes SCHED is locked
    NR_SCHED_ENSURE_LOCKED(&gNB->sched_lock);

    NR_SCHED_LOCK(&gNB->UE_info.mutex);
    UE_iterator(gNB->UE_info.connected_ue_list, UE)
    {
        NR_UE_sched_ctrl_t *sched_ctrl = &UE->UE_sched_ctrl;
        NR_mac_stats_t *stats = &UE->mac_stats;
        const int avg_rsrp = stats->num_rsrp_meas > 0 ? stats->cumul_rsrp / stats->num_rsrp_meas : 0;

        output += snprintf(output, end - output, "UE RNTI %04x CU-UE-ID ", UE->rnti);
        if (du_exists_f1_ue_data(UE->rnti))
        {
            f1_ue_data_t ued = du_get_f1_ue_data(UE->rnti);
            output += snprintf(output, end - output, "%d", ued.secondary_ue);
        }
        else
        {
            output += snprintf(output, end - output, "(none)");
        }

        bool in_sync = !sched_ctrl->ul_failure;
        output += snprintf(output,
                           end - output,
                           " %s PH %d dB PCMAX %d dBm, average RSRP %d (%d meas)\n",
                           in_sync ? "in-sync" : "out-of-sync",
                           sched_ctrl->ph,
                           sched_ctrl->pcmax,
                           avg_rsrp,
                           stats->num_rsrp_meas);

        if (sched_ctrl->CSI_report.cri_ri_li_pmi_cqi_report.print_report)
            output += snprintf(output,
                               end - output,
                               "UE %04x: CQI %d, RI %d, PMI (%d,%d)\n",
                               UE->rnti,
                               sched_ctrl->CSI_report.cri_ri_li_pmi_cqi_report.wb_cqi_1tb,
                               sched_ctrl->CSI_report.cri_ri_li_pmi_cqi_report.ri + 1,
                               sched_ctrl->CSI_report.cri_ri_li_pmi_cqi_report.pmi_x1,
                               sched_ctrl->CSI_report.cri_ri_li_pmi_cqi_report.pmi_x2);

        if (stats->srs_stats[0] != '\0')
        {
            output += snprintf(output, end - output, "UE %04x: %s\n", UE->rnti, stats->srs_stats);
        }

        output += snprintf(output,
                           end - output,
                           "UE %04x: dlsch_rounds ", UE->rnti);
        output += snprintf(output, end - output, "%" PRIu64, stats->dl.rounds[0]);
        for (int i = 1; i < gNB->dl_bler.harq_round_max; i++)
            output += snprintf(output, end - output, "/%" PRIu64, stats->dl.rounds[i]);

        output += snprintf(output,
                           end - output,
                           ", dlsch_errors %" PRIu64 ", pucch0_DTX %d, BLER %.5f MCS (%d) %d\n",
                           stats->dl.errors,
                           stats->pucch0_DTX,
                           sched_ctrl->dl_bler_stats.bler,
                           UE->current_DL_BWP.mcsTableIdx,
                           sched_ctrl->dl_bler_stats.mcs);
        if (reset_rsrp)
        {
            stats->num_rsrp_meas = 0;
            stats->cumul_rsrp = 0;
        }
        output += snprintf(output,
                           end - output,
                           "UE %04x: ulsch_rounds ", UE->rnti);
        output += snprintf(output, end - output, "%" PRIu64, stats->ul.rounds[0]);
        for (int i = 1; i < gNB->ul_bler.harq_round_max; i++)
            output += snprintf(output, end - output, "/%" PRIu64, stats->ul.rounds[i]);

        output += snprintf(output,
                           end - output,
                           ", ulsch_errors %" PRIu64 ", ulsch_DTX %d, BLER %.5f MCS (%d) %d (Qm %d deltaMCS %d dB) NPRB %d  SNR %d.%d dB\n",
                           stats->ul.errors,
                           stats->ulsch_DTX,
                           sched_ctrl->ul_bler_stats.bler,
                           UE->current_UL_BWP.mcs_table,
                           sched_ctrl->ul_bler_stats.mcs,
                           nr_get_Qm_ul(sched_ctrl->ul_bler_stats.mcs, UE->current_UL_BWP.mcs_table),
                           UE->mac_stats.deltaMCS,
                           UE->mac_stats.NPRB,
                           sched_ctrl->pusch_snrx10 / 10,
                           sched_ctrl->pusch_snrx10 % 10);
        output += snprintf(output,
                           end - output,
                           "UE %04x: MAC:    TX %14" PRIu64 " RX %14" PRIu64 " bytes\n",
                           UE->rnti, stats->dl.total_bytes, stats->ul.total_bytes);

        for (int i = 0; i < seq_arr_size(&sched_ctrl->lc_config); i++)
        {
            const nr_lc_config_t *c = seq_arr_at(&sched_ctrl->lc_config, i);
            output += snprintf(output,
                               end - output,
                               "UE %04x: LCID %d: TX %14" PRIu64 " RX %14" PRIu64 " bytes\n",
                               UE->rnti,
                               c->lcid,
                               stats->dl.lc_bytes[c->lcid],
                               stats->ul.lc_bytes[c->lcid]);
        }
    }
    NR_SCHED_UNLOCK(&gNB->UE_info.mutex);
    return output - begin;
}

static void mac_rrc_init(gNB_MAC_INST *mac, ngran_node_t node_type)
{
    switch (node_type)
    {
    case ngran_gNB_CU:
        AssertFatal(1 == 0, "nothing to do for CU\n");
        break;
    case ngran_gNB_DU:
        mac_rrc_ul_f1ap_init(&mac->mac_rrc);
        break;
    case ngran_gNB:
        mac_rrc_ul_direct_init(&mac->mac_rrc);
        break;
    default:
        AssertFatal(0 == 1, "Unknown node type %d\n", node_type);
        break;
    }
}

void mac_top_init_gNB(ngran_node_t node_type,
                      NR_ServingCellConfigCommon_t *scc,
                      NR_ServingCellConfig_t *scd,
                      const nr_mac_config_t *config,
                      const nr_rlc_configuration_t *default_rlc_config)
{
    module_id_t i;
    gNB_MAC_INST *nrmac;

    AssertFatal(RC.nb_nr_macrlc_inst == 1, "what is the point of calling %s() if you don't need exactly one MAC?\n", __func__);

    if (RC.nb_nr_macrlc_inst > 0)
    {

        const char *pub = getenv("NRMAC_ZMQ_PUB");
        if (!pub) { pub = "tcp://127.0.0.1:5557"; }

        const char *sub = getenv("NRMAC_ZMQ_SUB");
        if (!sub) { sub = "tcp://127.0.0.1:5558"; }
        
        if (!nrmac_zmq_init(pub, sub))
        {
            LOG_W(NR_MAC, "ZMQ init failed; continuing without ZMQ\n");
        }

        policy_init_defaults();

        RC.nrmac = (gNB_MAC_INST **)malloc16(RC.nb_nr_macrlc_inst * sizeof(gNB_MAC_INST *));

        AssertFatal(RC.nrmac != NULL, "can't ALLOCATE %zu Bytes for %d gNB_MAC_INST with size %zu \n",
                    RC.nb_nr_macrlc_inst * sizeof(gNB_MAC_INST *),
                    RC.nb_nr_macrlc_inst, sizeof(gNB_MAC_INST));

        for (i = 0; i < RC.nb_nr_macrlc_inst; i++)
        {

            RC.nrmac[i] = (gNB_MAC_INST *)malloc16(sizeof(gNB_MAC_INST));

            AssertFatal(RC.nrmac != NULL, "can't ALLOCATE %zu Bytes for %d gNB_MAC_INST with size %zu \n",
                        RC.nb_nr_macrlc_inst * sizeof(gNB_MAC_INST *),
                        RC.nb_nr_macrlc_inst, sizeof(gNB_MAC_INST));

            LOG_D(MAC, "[MAIN] ALLOCATE %zu Bytes for %d gNB_MAC_INST @ %p\n", sizeof(gNB_MAC_INST), RC.nb_nr_macrlc_inst, RC.mac);

            bzero(RC.nrmac[i], sizeof(gNB_MAC_INST));

            RC.nrmac[i]->Mod_id = i;

            RC.nrmac[i]->tag = (NR_TAG_t *)malloc(sizeof(NR_TAG_t));
            memset((void *)RC.nrmac[i]->tag, 0, sizeof(NR_TAG_t));

            RC.nrmac[i]->common_channels[0].ServingCellConfigCommon = scc;
            RC.nrmac[i]->radio_config = *config;
            RC.nrmac[i]->rlc_config = *default_rlc_config;

            RC.nrmac[i]->common_channels[0].pre_ServingCellConfig = scd;

            RC.nrmac[i]->first_MIB = true;
            RC.nrmac[i]->num_scheduled_prach_rx = 0;
            RC.nrmac[i]->common_channels[0].mib = get_new_MIB_NR(scc);

            RC.nrmac[i]->cset0_bwp_start = 0;
            RC.nrmac[i]->cset0_bwp_size = 0;

            pthread_mutex_init(&RC.nrmac[i]->sched_lock, NULL);

            pthread_mutex_init(&RC.nrmac[i]->UE_info.mutex, NULL);
            uid_linear_allocator_init(&RC.nrmac[i]->UE_info.uid_allocator);

            if (get_softmodem_params()->phy_test)
            {
                RC.nrmac[i]->pre_processor_dl = nr_preprocessor_phytest;
                RC.nrmac[i]->pre_processor_ul = nr_ul_preprocessor_phytest;
            }
            else
            {
                RC.nrmac[i]->pre_processor_dl = nr_init_dlsch_preprocessor(0);
                RC.nrmac[i]->pre_processor_ul = nr_init_ulsch_preprocessor(0);
            }
            if (!IS_SOFTMODEM_NOSTATS)
                threadCreate(&RC.nrmac[i]->stats_thread,
                             nrmac_stats_thread,
                             (void *)RC.nrmac[i],
                             "MAC_STATS",
                             -1,
                             sched_get_priority_min(SCHED_OAI) + 1);
            mac_rrc_init(RC.nrmac[i], node_type);
        } // END for (i = 0; i < RC.nb_nr_macrlc_inst; i++)

        nr_rlc_op_mode_t mode = NODE_IS_MONOLITHIC(node_type) ? NR_RLC_OP_MODE_MONO_GNB : NR_RLC_OP_MODE_SPLIT_GNB;
        int success = nr_rlc_module_init(mode);
        AssertFatal(success == 0, "Could not initialize RLC layer\n");
    }
    else
    {
        RC.nrmac = NULL;
    }

    // Initialize Linked-List for Active UEs
    for (i = 0; i < RC.nb_nr_macrlc_inst; i++)
    {
        nrmac = RC.nrmac[i];
        nrmac->if_inst = NR_IF_Module_init(i);
        memset(&nrmac->UE_info, 0, sizeof(nrmac->UE_info));
    }

    du_init_f1_ue_data();

    srand48(0);
}

void mac_top_destroy_gNB(gNB_MAC_INST *mac)
{
    NR_COMMON_channels_t *cc = &mac->common_channels[0];
    ASN_STRUCT_FREE(asn_DEF_NR_BCCH_BCH_Message, cc->mib);
    ASN_STRUCT_FREE(asn_DEF_NR_BCCH_DL_SCH_Message, cc->sib1);
    ASN_STRUCT_FREE(asn_DEF_NR_ServingCellConfig, cc->pre_ServingCellConfig);
    ASN_STRUCT_FREE(asn_DEF_NR_ServingCellConfigCommon, cc->ServingCellConfigCommon);
    NR_UEs_t *UE_info = &mac->UE_info;
    for (int i = 0; i < sizeofArray(UE_info->connected_ue_list); ++i)
        if (UE_info->connected_ue_list[i])
            delete_nr_ue_data(UE_info->connected_ue_list[i], cc, &UE_info->uid_allocator);
    for (int i = 0; i < sizeofArray(UE_info->access_ue_list); ++i)
        if (UE_info->access_ue_list[i])
            delete_nr_ue_data(UE_info->access_ue_list[i], cc, &UE_info->uid_allocator);
    if (mac->f1_config.setup_resp)
        free_f1ap_setup_response(mac->f1_config.setup_resp);
    free(mac->f1_config.setup_resp);
}

void nr_mac_send_f1_setup_req(void)
{
    gNB_MAC_INST *mac = RC.nrmac[0];
    DevAssert(mac);
    mac->mac_rrc.f1_setup_request(mac->f1_config.setup_req);
}
