/* Implementation of memory_object_lock_completed for pager library
   Copyright (C) 1994, 1995, 1996 Free Software Foundation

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
#include <stdio.h>

/* The kernel calls this (as described in <mach/memory_object.defs>)
   when a memory_object_lock_request call has completed.  Read this
   in combination with lock-object.c.  */
kern_return_t
_pager_S_memory_object_lock_completed (struct pager *p,
					    mach_port_t control,
					    vm_offset_t offset,
					    vm_size_t length)
{
  error_t err = 0;
  struct lock_request *lr;

  if (!p
      || p->port.class != _pager_class)
    return EOPNOTSUPP;

  pthread_mutex_lock (&p->interlock);

  /* Stale completion for a dead incarnation (takeover, see
     data-return.c): decrementing the successor's counters would
     corrupt its waits, so drop silently. */
  if (control != p->memobjcntl)
    {
      err = EPERM;
      goto out;
    }

  /* Do not deallocate control here: it is the message's MAKE_SEND
     copy, destroyed by the demuxer worker after we return (see
     object-init.c).  The stored reference is released only by
     _pager_free_structure.  */

  for (lr = p->lock_requests; lr; lr = lr->next)
    if (lr->start == offset && lr->end == offset + length)
      {
	if (lr->locks_pending > 0)
	  --lr->locks_pending;
	/* <= 0, not == 0: a takeover may have zeroed counters under
	   an in-flight completion, and a negative pending_writes
	   must still count as done or waiters never wake.  */
	if (lr->locks_pending <= 0 && lr->pending_writes <= 0)
	  pthread_cond_broadcast (&p->wakeup);
	break;
      }
      
 out:
  pthread_mutex_unlock (&p->interlock);

  return err;
}
