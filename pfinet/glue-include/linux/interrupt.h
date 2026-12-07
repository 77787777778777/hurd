#ifndef _HACK_INTERRUPT_H_
#define _HACK_INTERRUPT_H_

#include <linux/netdevice.h>
#include "pfinet.h"

#define in_interrupt()		(0)
#define synchronize_irq()	((void) 0)

#define synchronize_bh()	((void) 0) /* XXX ? */

/* The code that can call these are already entered holding
   global_lock.  */
#define start_bh_atomic()	((void) 0)
#define end_bh_atomic()		((void) 0)
/*
extern pthread_mutex_t net_bh_lock;
#define start_bh_atomic()	pthread_mutex_lock (&net_bh_lock)
#define end_bh_atomic()		pthread_mutex_unlock (&net_bh_lock)
*/

/* See sched.c::net_bh_worker comments.  */
extern pthread_cond_t net_bh_wakeup;
extern int net_bh_raised;
/* Stage 0 counter: broadcasts issued by mark_bh. Written by the
   demuxer thread under net_bh_lock (its only caller context),
   read racily by the stats printer; see ethernet.c. */
extern unsigned long net_bh_wakeups;

#define NET_BH	0xb00bee51

/* The only call to this ever reached is in net/core/dev.c::netif_rx,
   to announce having enqueued a packet on `backlog'.

   Coalescing (Stage 2 item 1): only broadcast on the 0->1 transition
   of net_bh_raised, mirroring net_bh_worker's check-and-clear under
   net_bh_lock in sched.c. The worker clears raised to 0 under
   net_bh_lock before running net_bh(), and every mark_bh caller
   (the ethernet demuxer, loopback) holds net_bh_lock, so the
   transition is race-free: while raised is 1 the worker is already
   awake or about to drain, and a new packet enqueued in that window
   is picked up by the drain-until-empty loop in net_bh(). If the
   worker has just cleared raised but not yet entered net_bh(), the
   next mark_bh sees 0 and broadcasts again, so no wakeup is lost. */
static inline void
mark_bh (int bh)
{
  assert_backtrace (bh == NET_BH);
  if (!net_bh_raised)
    {
      net_bh_raised = 1;
      net_bh_wakeups++;
      pthread_cond_broadcast (&net_bh_wakeup);
    }
}

void net_bh (void);
static inline void
init_bh (int bh, void (*fn) (void))
{
  assert_backtrace (bh == NET_BH);
  assert_backtrace (fn == &net_bh);
}

#endif
