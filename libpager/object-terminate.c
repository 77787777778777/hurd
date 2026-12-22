/* Implementation of memory_object_terminate for pager library
   Copyright (C) 1994, 1995, 1996, 1999, 2000 Free Software Foundation

   This program is free software; you can redistribute it and/or
   modify it under the terms of the GNU General Public License as
   published by the Free Software Foundation; either version 2, or (at
   your option) any later version.

   This program is distributed in the hope that it will be useful, but
   WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
   General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with this program; if not, write to the Free Software
   Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA. */

#include "priv.h"
#include "memory_object_S.h"
#include <stdlib.h>
#include <stdio.h>

/* Implement the object termination call from the kernel as described
   in <mach/memory_object.defs>.  The control/name rights here are
   MOVE_RECEIVE message copies owned by the demuxer destroy; never
   deallocate them or the stored pair here.  On a match,
   _pager_free_structure releases our counted stored refs (safe by
   name: the counted ref pins the name, see object-init.c); on a
   mismatch the stored pair is the live successor's.  */
kern_return_t
_pager_S_memory_object_terminate (struct pager *p,
				       mach_port_t control,
				       mach_port_t name)
{
  if (!p
      || p->port.class != _pager_class)
    return EOPNOTSUPP;

  pthread_mutex_lock (&p->interlock);

  if (control != p->memobjcntl || name != p->memobjname)
    {
      /* Expected on the takeover path: a successor object already
	 replaced this incarnation and the stored pair no longer
	 matches.  The demuxer destroy of the message copies releases
	 these rights; there is nothing else to do.  */
      goto out;
    }

  while (p->noterm)
    {
      p->termwaiting = 1;
      pthread_cond_wait (&p->wakeup, &p->interlock);
    }

  /* The kernel returns an object's dirty pages before it terminates it,
     and a pager's requests are handled in order, so those writes are
     done.  Lock requests still waiting on this incarnation need to know
     that it ended this way.  */
  p->terminated = p->incarnation;
  _pager_free_structure (p);

 out:
  pthread_mutex_unlock (&p->interlock);

  return 0;
}

/* Shared code for termination from memory_object_terminate and
   no-senders.  The pager must be locked.  This routine will
   deallocate all the ports and memory that pager P references.
   The stored control/name carry the counted reference taken by
   the init handler (see object-init.c), so deallocating them by
   name cannot hit a recycled name: the name stays ours until
   this deallocate.  */
void
_pager_free_structure (struct pager *p)
{
  int wakeup;
  struct lock_request *lr;
  struct attribute_request *ar;

  /* Invalidate the dead incarnation: bump the generation so any
     waiter still blocked in _pager_lock_object wakes promptly
     instead of waiting on counters that will never move.  Entries
     persist for reuse by the successor.  */
  p->incarnation++;
  wakeup = 0;
  for (lr = p->lock_requests; lr; lr = lr->next)
    {
      /* The dead incarnation's completions can never arrive (they
	 mismatch the successor's control port and are dropped), so
	 both counters must be reset here: leaving pending_writes
	 nonzero strands synchronous _pager_lock_object waiters in
	 their while loop forever.  */
      lr->locks_pending = 0;
      lr->pending_writes = 0;
      wakeup = 1;
    }
  for (ar = p->attribute_requests; ar; ar = ar->next)
    {
      ar->attrs_pending = 0;
      wakeup = 1;
    }

  if (wakeup)
    pthread_cond_broadcast (&p->wakeup);

  if (p->memobjcntl != MACH_PORT_NULL)
    {
      mach_port_deallocate (mach_task_self (), p->memobjcntl);
      p->memobjcntl = MACH_PORT_NULL;
    }
  if (p->memobjname != MACH_PORT_NULL)
    {
      mach_port_deallocate (mach_task_self (), p->memobjname);
      p->memobjname = MACH_PORT_NULL;
    }

  /* Free the pagemap */
  if (p->pagemapsize)
    {
      free (p->pagemap);
      p->pagemapsize = 0;
      p->pagemap = 0;
    }

  /* Preserve SHUTDOWN: it is terminal (the receive right is
     gone), even though the incarnation's ports and pagemap were
     just freed.  Other frees expect NOTINIT.  */
  if (p->pager_state != SHUTDOWN)
    p->pager_state = NOTINIT;
}
