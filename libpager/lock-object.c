/* Synchronous wrapper for memory_object_lock_request
   Copyright (C) 1993, 1994, 1996, 1997, 2000 Free Software Foundation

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

/* Request a lock from the kernel on pager P.  Parameters OFFSET,
   SIZE, SHOULD_RETURN, SHOULD_FLUSH, and LOCK_VALUE are as for
   memory_object_lock_request.  If SYNC is set, then wait for the
   operation to fully complete before returning.  */
error_t
_pager_lock_object (struct pager *p, 
		    vm_offset_t offset,
		    vm_size_t size,
		    int should_return,
		    int should_flush,
		    vm_prot_t lock_value,
		    int sync)
{
  vm_size_t i;
  struct lock_request *lr = 0;
  unsigned my_generation = 0;
  memory_object_control_t control;	/* snapshot, taken locked below */
  kern_return_t kr;

  pthread_mutex_lock (&p->interlock);
  if (p->pager_state == NOTINIT)
    {
      /* The kernel has no memory object for this pager: it has not sent
	 memory_object_init yet, or it has terminated the object, after
	 returning its dirty pages.  It holds no page of it, so there is
	 nothing to write back or to flush.  */
      pthread_mutex_unlock (&p->interlock);
      return 0;
    }
  if (p->pager_state != NORMAL)
    {
      pthread_mutex_unlock (&p->interlock);
      return EOPNOTSUPP;
    }

  if (sync)
    {
      /* Stamp the incarnation generation: if the pager is freed
	 or taken over while we wait, the generation moves and we
	 fail with EIO below rather than false success.  Joining a
	 reused entry restamps it; old waiters key on p->incarnation,
	 not lr->generation, so they still fail correctly.  */
      my_generation = p->incarnation;
      for (lr = p->lock_requests; lr; lr = lr->next)
	if (lr->start == offset && lr->end == offset + size)
	  {
	    if (lr->generation != my_generation)
	      {
		/* Only dead-incarnation waiters remain (or none):
		   join cleanly under the new generation.  Dead-
		   incarnation waiters still blocked on this entry
		   fail on the incarnation check below.  */
		lr->generation = my_generation;
		lr->error = 0;
	      }
	    lr->locks_pending++;
	    lr->threads_waiting++;
	    break;
	  }
      if (!lr)
	{
	  lr = malloc (sizeof (struct lock_request));
	  assert_backtrace (lr);
	  lr->start = offset;
	  lr->end = offset + size;
	  lr->pending_writes = 0;
	  lr->error = 0;
	  lr->generation = my_generation;
	  lr->locks_pending = 1;
	  lr->threads_waiting = 1;
	  lr->next = p->lock_requests;
	  if (lr->next)
	    lr->next->prevp = &lr->next;
	  lr->prevp = &p->lock_requests;
	  p->lock_requests = lr;
	}
    }

  /* The stored reference can go as soon as the interlock is released,
     and another port can get the name: then this would flush pages of
     another object.  Hold a reference for the call.  */
  control = p->memobjcntl;
  kr = mach_port_mod_refs (mach_task_self (), control,
			   MACH_PORT_RIGHT_SEND, 1);
  pthread_mutex_unlock (&p->interlock);
  if (! kr)
    {
      kr = memory_object_lock_request (control, offset, size,
				       should_return, should_flush,
				       lock_value,
				       sync ? p->port.port_right
				       : MACH_PORT_NULL);
      mach_port_deallocate (mach_task_self (), control);
    }
  pthread_mutex_lock (&p->interlock);
  /* A failed RPC sends no completion; undo our registration.
     Guard on the snapshot control as well as the generations:
     a takeover that already released our entry's ref and a
     successor that restamped the entry back to current would
     otherwise let this decrement steal the successor's
     pending count, waking its waiters early. */
  if (sync && kr && control == p->memobjcntl
      && lr->generation == my_generation
      && p->incarnation == my_generation && lr->locks_pending > 0)
    {
      if (--lr->locks_pending <= 0 && lr->pending_writes <= 0)
	pthread_cond_broadcast (&p->wakeup);
    }
  
  error_t err = 0;

  if (sync)
    {
      /* <= 0 counts as done: a counter driven negative by a
	 takeover racing an in-flight completion must not strand
	 this waiter (see data-return.c).  Wait only while our
	 generation is current and work is pending: a free bumps
	 the generation, zeroes the counters and broadcasts, so a
	 dead incarnation falls through to the EIO result below
	 instead of reporting false success.  Note lr->generation
	 is restamped by a successor registration reusing this
	 entry, which makes it equal to p->incarnation again but
	 still != my_generation for a dead-incarnation waiter.  */
      while (lr->generation == my_generation
	     && p->incarnation == my_generation
	     && (lr->locks_pending > 0 || lr->pending_writes > 0))
	pthread_cond_wait (&p->wakeup, &p->interlock);
      if (lr->generation == my_generation && p->terminated == my_generation)
	/* The kernel terminated the object before it answered us.  It
	   holds no page of it any more and the pages it returned have
	   been handled, so what is left to report is whether writing
	   them failed.  */
	err = lr->error;
      else if (kr || p->incarnation != my_generation)
	err = EIO;
      else
	{
	  /* Threads coalesced onto the same range share lr->error
	     (first failure wins for all of them).  A late joiner
	     can therefore inherit an earlier waiter's writeback
	     failure even if its own lock request completed cleanly:
	     conservative (fails safe, never reports false success),
	     at the cost of a spurious error for a redundant sync. */
	  err = lr->error;
	}
  
      if (! --lr->threads_waiting)
	{
	  *lr->prevp = lr->next;
	  if (lr->next)
	    lr->next->prevp = lr->prevp;
	  free (lr);
	}

      if (should_flush)
	{
	  vm_offset_t pm_offs = offset / __vm_page_size;

	  _pager_pagemap_resize (p, offset + size);
	  if (p->pagemapsize > pm_offs)
	    {
	      short *pm_entries = &p->pagemap[pm_offs];
	      vm_size_t bound = size / vm_page_size;

	      if (bound > p->pagemapsize)
		bound = p->pagemapsize;

	      for (i = 0; i < bound; i++)
		pm_entries[i] &= ~PM_INCORE;
	    }
	}
    }

  pthread_mutex_unlock (&p->interlock);
  return err;
}
