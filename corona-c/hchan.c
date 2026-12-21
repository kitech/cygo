#include <assert.h>
#include "chan.h"
#include "hchan.h"
#include "coronapriv.h"

// wrapper chan_t with fiber integeration

crn_hcdata* crn_hcdata_new(fiber* gr) {
    crn_hcdata* d = (crn_hcdata*)crn_gc_malloc(sizeof(crn_hcdata));
    d->gr = gr;
    d->grid = gr->id;
    d->mcid = gr->mcid;
    d->success = 0;
    d->sel_success = nilptr;
    d->frombuf = 0;
    return d;
}
void crn_hcdata_free(crn_hcdata* d) {
    d->rvelem = nilptr;
    // 该 hcdt 可能已被并发 waker/close 从 recvq/sendq 摘走，resume 路径
    // 仍会读 grid/mcid。恢复显式回收；回归若复现 UAF，修 resume/归属，
    // 不再用“交给 GC”掩盖。
    crn_gc_free(d);
}
int crn_hcdata_tryclaim(crn_hcdata* d) {
    if (d->sel_success != nilptr) {
        if (!cxatomic_casint(d->sel_success, 0, 1)) { return 0; }
        cxatomic_setint(&d->success, 1);
        return 1;
    }
    return cxatomic_casint(&d->success, 0, 1);
}
void crn_hcdata_woke_set(crn_hcdata*d, fiber* wkgr, crn_hchan* hc, int wkcase, void* elem) {
    d->wokeby = wkgr;
    d->wokeby_grid = wkgr->id;
    d->wokeby_mcid = wkgr->mcid;
    d->wokehc = hc;
    d->wokecase = wkcase;
    if (wkcase == caseSend) {
        d->sdelem = elem;
    }else if (wkcase == caseRecv) {
        *d->rvelem = elem;
    }else{
    }
}

static void crn_hchan_finalizer(void* hc) {
    linfo("hchan dtor %p %d\n", hc, crn_gettid());
    // assert(1==2);
}

crn_hchan* crn_hchan_new(int cap) {
    crn_hchan* hc = (crn_hchan*)crn_gc_malloc(sizeof(crn_hchan));
    pmutex_init(&hc->lock, nilptr);
    crn_set_finalizer(hc, crn_hchan_finalizer);
    hc->c = chan_init(cap);  // why 248 cause hc gced too early?
    hc->cap = cap;

    // only support max 32 concurrent fibers on one hchan
    // should enough
    hc->recvq = szqueue_init(256);
    hc->sendq = szqueue_init(256);

    return hc;
}

// TODO non fiber thread should works also
int crn_hchan_close(crn_hchan* hc) {
    if (!cxatomic_casint(&hc->closed, 0, 1)) {
        return true;
    }

    fiber* mygr = crn_fiber_getcur();
    assert(mygr != nilptr);

    pmutex_lock(&hc->lock);
    // collect waiters first, then unlock and wake them: resume_one may run a
    // woken fiber on this same thread, and a select fiber re-locks hc->lock
    // first thing (crn_sellock) -> would self-deadlock while we hold it
    // 持锁期间完成 woke_set 并快照 gr/grid/mcid：解锁后 select 属主可能
    // 释放 hcdt，再解引用就是 UAF。
    struct crn_wake { fiber* gr; int grid; int mcid; };
    struct crn_wake wakers[512];
    int nwake = 0;
    int qsz = hc->recvq->size;
    if (qsz > 0) { linfo("discard recvq %d\n", qsz); }
    while (nwake < 512) {
        crn_hcdata* hcdt = (crn_hcdata*)szqueue_remove(hc->recvq);
        if (hcdt == nilptr) break;
        if (hcdt->gr == nilptr) break;
        if (!crn_hcdata_tryclaim(hcdt)) { continue; }
        wakers[nwake].gr = hcdt->gr;
        wakers[nwake].grid = hcdt->grid;
        wakers[nwake].mcid = hcdt->mcid;
        crn_hcdata_woke_set(hcdt, mygr, hc, caseClose, nilptr);
        nwake++;
    }
    qsz = hc->sendq->size;
    if (qsz > 0) { linfo("discard sendq %d\n", qsz); }
    while (nwake < 512) {
        crn_hcdata* hcdt = (crn_hcdata*)szqueue_remove(hc->sendq);
        if (hcdt == nilptr) break;
        if (hcdt->gr == nilptr) break;
        if (!crn_hcdata_tryclaim(hcdt)) { continue; }
        wakers[nwake].gr = hcdt->gr;
        wakers[nwake].grid = hcdt->grid;
        wakers[nwake].mcid = hcdt->mcid;
        crn_hcdata_woke_set(hcdt, mygr, hc, caseClose, nilptr);
        nwake++;
    }
    pmutex_unlock(&hc->lock);

    // do NOT dispose recvq/sendq: szqueue internals are all GC memory
    // (szqueue_init uses crn_gc_malloc) and woken fibers may still touch
    // these queues concurrently. GC reclaims them with hc.

    for (int i = 0; i < nwake; i++) {
        crn_procer_resume_one(wakers[i].gr, 0, wakers[i].grid, wakers[i].mcid);
        // hcdata_free(hcdt);
    }

    int bufsz = chan_size(hc->c);
    if (bufsz > 0) { lwarn("discard bufsz %d\n", bufsz); }
    // do NOT dispose/bzero/free hc here:
    // - parked fibers' hcdata holds wokehc = hc
    // - chan_dispose would destroy a mutex/cond other fibers may block on
    // - bzero would zero the pthread_mutex_t before unlock (UB)
    // hc (and its buffer chan, recvq/sendq) is GC-managed; finalizer cleans up.
    // Note: crn_gc_free is a no-op today, so the old bzero+free was silently
    // corrupting live memory. Keep closed=1 (set by the CAS at entry).

    return true;
}
int crn_hchan_is_closed(crn_hchan* hc) {
    return cxatomic_getint(&hc->closed);
}
int crn_hchan_cap(crn_hchan* hc) { return hc->cap; }
int crn_hchan_len(crn_hchan* hc) { return chan_size(hc->c); }

// TODO when sending/recving, hchan closed case
// TODO non fiber thread should works also
// if bufed, all data must enqueue
int crn_hchan_send(crn_hchan* hc, void* data) {
    fiber* mygr = crn_fiber_getcur();
    assert(mygr != nilptr);

    pmutex_lock(&hc->lock);
    // TODO hchan closed case — implemented: send on closed chan fails
    if (crn_hchan_is_closed(hc)) {
        pmutex_unlock(&hc->lock);
        return 0;
    }
    if (hc->cap == 0) {
        // if any fiber waiting, put data to it elem and then wakeup
        // else put self to sendq and then parking self

        crn_hcdata* hcdt = nilptr;
        for (;;) {
            hcdt = (crn_hcdata*)szqueue_remove(hc->recvq);
            if (hcdt == nilptr) break;
            if (crn_hcdata_tryclaim(hcdt)) break;
        }
        if (hcdt != nilptr) {
            fiber* gr = hcdt->gr;
            // 持锁快照：解锁后 select 属主可能已 crn_hcdata_free(hcdt)，
            // 再读 hcdt->grid/mcid 会读到已回收内存（mcid 变垃圾导致误 resume）。
            int hgrid = hcdt->grid;
            int hmcid = hcdt->mcid;
            // assert(gr->id == hcdt->grid);
            crn_hcdata_woke_set(hcdt, mygr, hc, caseRecv, data);
            linfo("resume recver %d/%d by %d/%d\n", hgrid, hmcid, mygr->id, mygr->mcid);
            pmutex_unlock(&hc->lock);
            crn_procer_resume_one(gr, 0, hgrid, hmcid);
            return 1;
        }

        // cannot send directly
        if (hcdt == nilptr) {
            // put data to my hcelem, put self to sendq, then parking self
            crn_hcdata* hcdt = crn_hcdata_new(mygr);
            hcdt->sdelem = data;
            int rv = szqueue_add(hc->sendq, hcdt);
            assert(rv != -1);
            linfo("yield me sender %d/%d %p\n", mygr->id, mygr->mcid, data);
            mygr->hclock = &hc->lock;
            crn_procer_yield(-1, YIELD_TYPE_CHAN_SEND);
            // woken by close: send fails
            if (crn_hchan_is_closed(hc)) { return 0; }
            return 1;
        }
    } else {
	int bufsz = 0;
    bufed_send:
        // if not full, enqueue data
        // if full, put self in sendq, then parking
        bufsz = chan_size(hc->c);
        if (bufsz < hc->cap) {
	    int sz0 = chan_size(hc->c);
            chan_send(hc->c, data);
	    int sz1 = chan_size(hc->c);
	    /* lwarn("sz0 %d sz1 %d\n", sz0, sz1); */
	    assert ((sz0+1) == sz1);
            crn_hcdata* hcdt = nilptr;
            for (;;) {
                hcdt = (crn_hcdata*)szqueue_remove(hc->recvq);
                if (hcdt == nilptr) break;
                if (crn_hcdata_tryclaim(hcdt)) break;
            }
	    if (hcdt != nilptr) {
		fiber* gr = hcdt->gr;
		if (gr != nilptr) {
		    assert(gr->id == hcdt->grid);
		    // 持锁快照，解锁后 hcdt 可能被 select 属主释放
		    int hgrid = hcdt->grid;
		    int hmcid = hcdt->mcid;
		    hcdt->frombuf = 1;
		    crn_hcdata_woke_set(hcdt, mygr, hc, caseRecv, data);
		    // unlock BEFORE resume: resume may run the woken fiber on
		    // this same thread; it may immediately relock hc->lock
		    pmutex_unlock(&hc->lock);
		    crn_procer_resume_one(gr, 0, hgrid, hmcid);
		    return 1;
		}
	    }
            pmutex_unlock(&hc->lock);
            return 1;
        }else{
            // if has recvq, put to peer hcelem, wakeup peer and return
            // put data to my hcelem, put self to sendq, then parking self
            crn_hcdata* hcdt = nilptr;
            for (;;) {
                hcdt = (crn_hcdata*)szqueue_remove(hc->recvq);
                if (hcdt == nilptr) {
                    // buffer full and nobody waiting: park self in sendq below
                    goto bufed_send_park;
                }
                if (crn_hcdata_tryclaim(hcdt)) break;
            }
            fiber* gr = hcdt->gr;
            if (gr != nilptr) {
                // assert(gr->id == hcdt->grid);
                // 持锁快照，解锁后 hcdt 可能被 select 属主释放
                int hgrid = hcdt->grid;
                int hmcid = hcdt->mcid;
                crn_hcdata_woke_set(hcdt, mygr, hc, caseRecv, data);
                // unlock BEFORE resume, same reason as the branch above
                pmutex_unlock(&hc->lock);
                crn_procer_resume_one(gr, 0, hgrid, hmcid);
                return 1;
            }

        bufed_send_park:
            hcdt = crn_hcdata_new(mygr);
            hcdt->sdelem = data;
            int rv = szqueue_add(hc->sendq, hcdt);
            assert(rv != -1);

            pmutex_unlock(&hc->lock);
            crn_procer_yield(-1, YIELD_TYPE_CHAN_SEND);
	    /* goto bufed_send; */
            // woken by close: send fails, no receiver took the data
            if (crn_hchan_is_closed(hc)) { return 0; }
            return 1;
        }
    }
}

int crn_hchan_recv(crn_hchan* hc, void** pdata) {
    fiber* mygr = crn_fiber_getcur();
    assert(mygr != nilptr);

    int bufed = hc->cap > 0;
    if (hc->cap == 0) {
        // if have elem not nil, get it
        // else if any sendq, wakeup them,
        // else parking

    nobufed_recv:
	pmutex_lock(&hc->lock);
	if (crn_hchan_is_closed(hc)) {
	    pmutex_unlock(&hc->lock);
	    *pdata = nilptr;
	    return 0;
	}
        crn_hcdata* hcdt = nilptr;
        for (;;) {
            hcdt = (crn_hcdata*)szqueue_remove(hc->sendq);
            if (hcdt == nilptr) break;
            if (crn_hcdata_tryclaim(hcdt)) break;
        }
        if (hcdt != nilptr) {
            fiber* gr = hcdt->gr;
            // assert(gr->id == hcdt->grid);
            void* sval = hcdt->sdelem;
            *pdata = sval;
            // 持锁快照，解锁后 hcdt 可能被 select 属主释放
            int hgrid = hcdt->grid;
            int hmcid = hcdt->mcid;
            crn_hcdata_woke_set(hcdt, mygr, hc, caseSend, sval);
            linfo("resume sender %d/%d by %d/%d\n", hgrid, hmcid, mygr->id, mygr->mcid);
            pmutex_unlock(&hc->lock);
            crn_procer_resume_one(gr, 0, hgrid, hmcid);
            return 1;
        }

        // cannot recv directly
        {
            crn_hcdata* hcdt = crn_hcdata_new(mygr);
            hcdt->rvelem = pdata;
            int rv = szqueue_add(hc->recvq, hcdt);
            assert(rv != -1);
            // linfo("chan recv %d\n", mygr->id);
            linfo("yield recver %d/%d, qc %d ch=%p\n", mygr->id, mygr->mcid, hc->recvq->size, hc);
            mygr->hclock = &hc->lock; // what means?
            crn_procer_yield(-1, YIELD_TYPE_CHAN_RECV);
            // woken by close: no data was written into *pdata
            if (crn_hchan_is_closed(hc)) {
                *pdata = nilptr;
                return 0;
            }
            assert(*pdata != invalidptr);
            return 1;
        }
    }else{
        // if size > 0, recv right now
        // if empty then put self in recvq, then parking
        // else parking
    bufed_recv:
	pmutex_lock(&hc->lock);
	if (crn_hchan_is_closed(hc)) {
	    pmutex_unlock(&hc->lock);
	    *pdata = nilptr;
	    return 0;
	}
        int bufsz = chan_size(hc->c);
        if (bufsz > 0) {
	    int sz0 = chan_size(hc->c);
            chan_recv(hc->c, pdata);
	    int sz1 = chan_size(hc->c);
	    assert ((sz0-1) == sz1);
	    /* lwarn("sz0 %d sz1 %d\n", sz0, sz1); */
            fiber* wgr = nilptr;
            int wgrid = 0;
            int wmcid = 0;
            for (;;) {
                crn_hcdata* hcdt = (crn_hcdata*)szqueue_remove(hc->sendq);
                if (hcdt == nilptr) break;
                if (hcdt->gr == nilptr) continue;
                if (!crn_hcdata_tryclaim(hcdt)) continue;
                void* sval = hcdt->sdelem;
                chan_send(hc->c, sval);
                wgr = hcdt->gr;
                wgrid = hcdt->grid;
                wmcid = hcdt->mcid;
                crn_hcdata_woke_set(hcdt, mygr, hc, caseSend, sval);
                break;
            }
            pmutex_unlock(&hc->lock);
            if (wgr != nilptr) {
                crn_procer_resume_one(wgr, 0, wgrid, wmcid);
            }
            return 1;
        }

        crn_hcdata* hcdt = nilptr;
        for (;;) {
            hcdt = (crn_hcdata*)szqueue_remove(hc->sendq);
            if (hcdt == nilptr) break;
            if (crn_hcdata_tryclaim(hcdt)) break;
        }
	if (hcdt != nilptr) {
	    fiber* gr = hcdt->gr;
	    if (gr != nilptr) {
		// assert(gr->id == hcdt->grid);
		void* sval = hcdt->sdelem;
		*pdata = sval;
		// 持锁快照，解锁后 hcdt 可能被 select 属主释放
		int hgrid = hcdt->grid;
		int hmcid = hcdt->mcid;
		crn_hcdata_woke_set(hcdt, mygr, hc, caseSend, sval);
		pmutex_unlock(&hc->lock);
		crn_procer_resume_one(gr, 0, hgrid, hmcid);
		return 1;
	    }

	}

	hcdt = crn_hcdata_new(mygr);
	hcdt->rvelem = pdata;
	int rv = szqueue_add(hc->recvq, hcdt);
	assert(rv != -1);

        pmutex_unlock(&hc->lock);
	/* printf("recver yield %s:%d\n", __FILE__, __LINE__); */
	/* mygr->hclock = &hc->lock; // what means? */
        crn_procer_yield(-1, YIELD_TYPE_CHAN_RECV);
        // woken by close: the queue is gone, do not loop back into it
        if (crn_hchan_is_closed(hc)) {
            *pdata = nilptr;
            return 0;
        }
	goto bufed_recv;
    }
}

// https://ninokop.github.io/2017/11/07/Go-Channel%E7%9A%84%E5%AE%9E%E7%8E%B0/
