#ifndef _HCHAN_H_
#define _HCHAN_H_

#include <stdbool.h>
#include <stdint.h>
// #include <threads.h>

// typedef struct hchan hchan;

typedef struct crn_hchan {
    chan_t* c;
    int cap;
    pmutex_t lock;
    szqueue_t* recvq; // fiber*
    szqueue_t* sendq; // fiber*
    int closed;
} crn_hchan;

typedef struct crn_hcdata  {
    int grid;
    int mcid;
    fiber* gr;
    void* sdelem;
    void** rvelem;
    int wokeby_grid;
    int wokeby_mcid;
    int wokecase; // caseSend/caseRecv
    fiber* wokeby; //
    void* wokehc; // hchan*
    int success; // 0=可被唤醒，1=已被 waker 认领
    int* sel_success; // select 多 case 共享认领标志，非 select 为 NULL
    int frombuf; // 1=数据已放进 buffer，唤醒的 select recv 需从 buffer 取出
} crn_hcdata;

int crn_hchan_is_closed(crn_hchan* hc);
int crn_hchan_cap(crn_hchan* hc);
int crn_hchan_len(crn_hchan* hc);

crn_hcdata* crn_hcdata_new(fiber* gr);
void crn_hcdata_free(crn_hcdata* d);
int crn_hcdata_tryclaim(crn_hcdata* d);
void crn_hcdata_woke_set(crn_hcdata* d, fiber* wkgr, crn_hchan* hc, int wkcase, void* elem);

typedef struct crn_scase crn_scase;
crn_scase* crn_scase_new(crn_hchan* hc, uint16_t kind, void* elem);
void crn_scase_free(crn_scase* cas);

#endif
