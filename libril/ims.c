/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include <arpa/inet.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <log/log.h>

#include "ims.h"

/*
 * The Balong RIL never reports the P-CSCF of the IMS PDN, and the ^NDISDUP it
 * brings the PDN up with does not even request one from the network. Only
 * +CGACT on a context with the P-CSCF discovery and IM CN flags does, but
 * that does not bind the PDN to a network interface.
 *
 * So before the RIL brings the IMS PDN up, briefly activate it with +CGACT,
 * read the P-CSCF and tear it down again. Then add the addresses to every
 * data call response for that context.
 */

#define MAX_RILS 2
#define MAX_PCSCF 128

typedef struct ATLine {
    struct ATLine* next;
    char* line;
} ATLine;

typedef struct {
    int success;
    char* finalResponse;
    ATLine* intermediates;
} ATResponse;

typedef struct {
    int status;
    int suggestedRetryTime;
    int cid;
    int active;
    char* type;
    char* ifname;
    char* addresses;
    char* dnses;
    char* gateways;
    char* pcscf;
    int mtu;
} RIL_Data_Call_Response_v11;

typedef int (*send_at_command_t)(const char* cmd, ATResponse** resp);
typedef int (*send_multiline_t)(const char* cmd, const char* prefix, ATResponse** resp);
typedef void (*free_at_response_t)(ATResponse* resp);

/* One IMS context per RIL instance, keyed by the library base */
static struct {
    void* base;
    int cid;
    char ifname[16];
    char pcscf[MAX_PCSCF];
} ims[MAX_RILS];
static pthread_mutex_t ims_lock = PTHREAD_MUTEX_INITIALIZER;

static void* caller_base(const void* caller, const char** name) {
    Dl_info info;
    if (!dladdr(caller, &info) || !info.dli_fname) return NULL;
    if (name) *name = info.dli_fname;
    return info.dli_fbase;
}

static void set_ims(void* base, int cid, const char* pcscf) {
    int i, slot = -1;

    pthread_mutex_lock(&ims_lock);
    for (i = 0; i < MAX_RILS; i++) {
        if (ims[i].base == base) { slot = i; break; }
        if (slot < 0 && !ims[i].base) slot = i;
    }
    if (slot >= 0) {
        ims[slot].base = pcscf ? base : NULL;
        ims[slot].cid = cid;
        ims[slot].ifname[0] = '\0';
        snprintf(ims[slot].pcscf, MAX_PCSCF, "%s", pcscf ? pcscf : "");
    }
    pthread_mutex_unlock(&ims_lock);
}

/*
 * Copies the P-CSCF list of the IMS context, returns 0 if there is none.
 * Unsolicited data call lists may come from another RIL instance than the
 * one that brought the PDN up, so match those by the interface name.
 */
static int get_ims(void* base, int cid, const char* ifname, char* out) {
    int i, found = 0;

    pthread_mutex_lock(&ims_lock);
    for (i = 0; i < MAX_RILS && !found; i++) {
        if (!ims[i].base || ims[i].cid != cid || !ims[i].pcscf[0]) continue;
        if (ims[i].base == base) {
            if (ifname) snprintf(ims[i].ifname, sizeof(ims[i].ifname), "%s", ifname);
            found = 1;
        } else if (ifname && ims[i].ifname[0] && !strcmp(ims[i].ifname, ifname)) {
            found = 1;
        }
        if (found) memcpy(out, ims[i].pcscf, MAX_PCSCF);
    }
    pthread_mutex_unlock(&ims_lock);
    return found;
}

/* "a.b.c.d" or "a.b.c.d.e.f...", 16 octets, as reported by +CGCONTRDP */
static int format_addr(const char* in, size_t len, char* out, size_t out_len) {
    unsigned char bytes[16];
    char tmp[80];
    int n = 0;
    char* save = NULL;

    if (!len || len >= sizeof(tmp)) return 0;
    memcpy(tmp, in, len);
    tmp[len] = '\0';
    for (char* tok = strtok_r(tmp, ".", &save); tok; tok = strtok_r(NULL, ".", &save)) {
        if (n == 16) return 0;
        bytes[n++] = (unsigned char)atoi(tok);
    }
    if (n == 4) return inet_ntop(AF_INET, bytes, out, out_len) != NULL;
    if (n == 16) return inet_ntop(AF_INET6, bytes, out, out_len) != NULL;
    return 0;
}

/*
 * +CGCONTRDP: <cid>,<bearer>,<apn>,<addr>,<gw>,<dns1>,<dns2>,<pcscf1>,<pcscf2>,...
 * One line per IP type, collect the P-CSCFs of all of them.
 */
static void parse_pcscf(const char* line, char* out) {
    const char* p = line;
    int field = 0;

    while (*p) {
        const char* start = p;
        const char* end;

        if (*p == '"') {
            end = strchr(++start, '"');
            if (!end) return;
            p = end + 1;
        } else {
            end = start + strcspn(start, ",");
            p = end;
        }

        if (field == 7 || field == 8) {
            char addr[INET6_ADDRSTRLEN];
            if (format_addr(start, end - start, addr, sizeof(addr)) && !strstr(out, addr) &&
                strlen(out) + strlen(addr) + 2 < MAX_PCSCF) {
                if (*out) strcat(out, " ");
                strcat(out, addr);
            }
        }

        if (*p == ',') p++;
        else if (*p) return;
        field++;
    }
}

static void probe_pcscf(void* handle, void* base, int cid) {
    send_at_command_t send = (send_at_command_t)dlsym(handle, "SendAtCommand");
    send_multiline_t send_multi = (send_multiline_t)dlsym(handle, "SendMultilineAtCommand");
    free_at_response_t free_resp = (free_at_response_t)dlsym(handle, "FreeAtResponse");
    ATResponse* resp = NULL;
    char cmd[32], pcscf[MAX_PCSCF] = "";

    set_ims(base, cid, NULL);
    if (!send || !send_multi || !free_resp) {
        ALOGE("Failed to resolve the RIL helpers");
        return;
    }

    snprintf(cmd, sizeof(cmd), "AT+CGACT=1,%d", cid);
    if (send(cmd, &resp) < 0 || !resp || !resp->success) {
        ALOGE("Failed to activate IMS context %d", cid);
        if (resp) free_resp(resp);
        return;
    }
    free_resp(resp);
    resp = NULL;

    snprintf(cmd, sizeof(cmd), "AT+CGCONTRDP=%d", cid);
    if (send_multi(cmd, "+CGCONTRDP:", &resp) >= 0 && resp && resp->success) {
        for (ATLine* l = resp->intermediates; l; l = l->next) {
            if (l->line && !strncmp(l->line, "+CGCONTRDP:", 11)) {
                const char* p = l->line + 11;
                while (*p == ' ') p++;
                parse_pcscf(p, pcscf);
            }
        }
    }
    if (resp) free_resp(resp);
    resp = NULL;

    snprintf(cmd, sizeof(cmd), "AT+CGACT=0,%d", cid);
    send(cmd, &resp);
    if (resp) free_resp(resp);

    if (*pcscf) {
        ALOGI("IMS context %d: P-CSCF %s", cid, pcscf);
        set_ims(base, cid, pcscf);
    } else {
        ALOGE("IMS context %d: no P-CSCF", cid);
    }
}

/* AT+CGDCONT=<cid>,"<type>","<apn>" with nothing after the APN */
static int context_cid(const char* cmd, int* is_ims) {
    const char* apn;
    int cid, n = 0;

    if (sscanf(cmd, "AT+CGDCONT=%d,%n", &cid, &n) != 1 || !n) return -1;
    apn = strrchr(cmd, ',');
    *is_ims = apn && !strcasecmp(apn, ",\"ims\"");
    return cid;
}

/* AT^NDISDUP=<cid>,1,"ims" with no credentials */
static int ims_bringup_cid(const char* cmd) {
    char apn[8];
    int cid, n = 0;

    if (sscanf(cmd, "AT^NDISDUP=%d,1,\"%7[^\"]\"%n", &cid, apn, &n) != 2 || !n) return -1;
    return cmd[n] == '\0' && !strcasecmp(apn, "ims") ? cid : -1;
}

int SendAtCommand(const char* cmd, ATResponse** resp) {
    const char* name = NULL;
    void* base = caller_base(__builtin_return_address(0), &name);
    void* handle = name ? dlopen(name, RTLD_NOW | RTLD_NOLOAD) : NULL;
    send_at_command_t fn = handle ? (send_at_command_t)dlsym(handle, "SendAtCommand") : NULL;
    char buf[128];
    int cid, is_ims = 0, ret;

    /* Every modem has its own RIL instance, call back into the right one */
    if (!fn) {
        ALOGE("Failed to resolve SendAtCommand");
        if (handle) dlclose(handle);
        return -1;
    }

    if (cmd && (cid = context_cid(cmd, &is_ims)) >= 0) {
        if (!is_ims) {
            char unused[MAX_PCSCF];
            if (get_ims(base, cid, NULL, unused)) set_ims(base, cid, NULL);
        } else if (snprintf(buf, sizeof(buf), "%s,\"\",0,0,0,0,1,1", cmd) < (int)sizeof(buf)) {
            cmd = buf;
        }
    } else if (cmd && (cid = ims_bringup_cid(cmd)) >= 0) {
        probe_pcscf(handle, base, cid);
    }

    ret = fn(cmd, resp);
    dlclose(handle);
    return ret;
}

void* imsAddPcscf(const void* caller, const void* data, size_t len, void** bufs_out) {
    void* base = caller_base(caller, NULL);
    char(**bufs)[MAX_PCSCF] = (char(**)[MAX_PCSCF])bufs_out;
    const RIL_Data_Call_Response_v11* in = data;
    RIL_Data_Call_Response_v11* out = NULL;
    size_t i, count;

    if (!data || !len || len % sizeof(*in)) return NULL;
    count = len / sizeof(*in);

    for (i = 0; i < count; i++) {
        char pcscf[MAX_PCSCF];

        if (in[i].pcscf && in[i].pcscf[0]) continue;
        if (!in[i].ifname || strncmp(in[i].ifname, "rmnet", 5)) continue;
        if (!get_ims(base, in[i].cid, in[i].ifname, pcscf)) continue;

        if (!out) {
            out = malloc(len);
            *bufs = calloc(count, MAX_PCSCF);
            if (!out || !*bufs) {
                free(out);
                free(*bufs);
                *bufs = NULL;
                return NULL;
            }
            memcpy(out, in, len);
        }
        memcpy((*bufs)[i], pcscf, MAX_PCSCF);
        out[i].pcscf = (*bufs)[i];
    }
    return out;
}
