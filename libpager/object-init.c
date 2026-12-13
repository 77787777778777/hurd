/* Implementation of memory_object_init for pager library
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

/* Counted ownership: init's control/name arrive MAKE_SEND in the
   request message copy.  That copy is destroyed by the demuxer
   after this handler returns, so it cannot be the stored reference;
   store instead one extra mach_port_mod_refs() reference taken
   here, while the message copy still pins the name.  The counted
   reference keeps the numeric name ours until we deallocate it,
   which makes later deallocation by name safe even if a successor
   init was already received.  Handlers must never deallocate the
   message's copies themselves.  */
/* Implement the object initialiation call as described in
   <mach/memory_object.defs>.  */
kern_return_t
_pager_S_memory_object_init (struct pager *p,
				  mach_port_t control,
				  mach_port_t name,
				  vm_size_t pagesize)
{
  kern_return_t kr;

  if (!p
      || p->port.class != _pager_class)
    return EOPNOTSUPP;

  pthread_mutex_lock (&p->interlock);

  if (pagesize != __vm_page_size)
    {
      printf ("incg init: bad page size");
      goto out;
    }

  if (p->pager_state == SHUTDOWN)
    {
      /* pager_shutdown is terminal for this pager (it destroyed
	 the receive right): never resurrect it.  Drop the init; the
	 demuxer destroy releases the message copies.  */
      goto out;
    }

  if (p->pager_state == NORMAL)
    {
      /* New object on this port before the old terminate was
	 processed (the kernel queues terminate asynchronously when
	 the last reference drops).  Take over now: dropping the init
	 strands the new object's faults on PAGER_READY, and queueing
	 it for replay loses if the queued rights die first.  Once
	 handlers drain (below), the free resets pagemap and counters
	 and wakes the dead incarnation's waiters; the late terminate
	 then mismatches the stored pair and is ignored.  */
      /* Wait out data_return/data_request BEFORE freeing: they
	 hold noterm across pagemap use and I/O, and freeing first
	 would pull the pagemap and counters from under them.  New
	 lock registrations during the wait are zeroed and woken
	 by the free below.  */
      while (p->noterm)
	{
	  p->termwaiting = 1;
	  pthread_cond_wait (&p->wakeup, &p->interlock);
	}

      _pager_free_structure (p);
    }

  /* Take our own counted references before storing (see the note
     above).  On failure, do not store a name we do not own: stay
     NOTINIT and let the demuxer destroy release the copies.  */
  kr = mach_port_mod_refs (mach_task_self (), control,
			   MACH_PORT_RIGHT_SEND, 1);
  if (kr)
    {
      printf ("pager init: cannot reference control port %u (%d)\n",
	      control, kr);
      goto out;
    }
  kr = mach_port_mod_refs (mach_task_self (), name,
			   MACH_PORT_RIGHT_SEND, 1);
  if (kr)
    {
      mach_port_deallocate (mach_task_self (), control);
      printf ("pager init: cannot reference name port %u (%d)\n",
	      name, kr);
      goto out;
    }

  p->memobjcntl = control;
  p->memobjname = name;

  kr = memory_object_ready (control, p->may_cache, p->copy_strategy);
  if (kr)
    {
      /* Readiness failed: the object is dead or dying.  Stay
	 NOTINIT so a later init can take over cleanly, and drop our
	 counted references (the demuxer destroy releases the message
	 copies).  */
      printf ("pager init: memory_object_ready failed %d ctl=%u\n",
	      kr, control);
      p->memobjcntl = MACH_PORT_NULL;
      p->memobjname = MACH_PORT_NULL;
      mach_port_deallocate (mach_task_self (), control);
      mach_port_deallocate (mach_task_self (), name);
      goto out;
    }

  p->pager_state = NORMAL;

 out:
  pthread_mutex_unlock (&p->interlock);

  return 0;
}
