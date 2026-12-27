/* Changing pager attributes synchronously
   Copyright (C) 1994, 1996 Free Software Foundation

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
#include <assert-backtrace.h>

/* Change the attributes of the memory object underlying pager P.
   Arguments MAY_CACHE and COPY_STRATEGY are as for
   memory_object_change_attributes.  Wait for the kernel to report
   completion if WAIT is set.  */
void
pager_change_attributes (struct pager *p,
 			 boolean_t may_cache,
 			 memory_object_copy_strategy_t copy_strategy,
			 int wait)
{
  struct attribute_request *ar = 0;
  unsigned my_generation = 0;
  memory_object_control_t control;
  kern_return_t kr;

  pthread_mutex_lock (&p->interlock);

  /* If there's nothing to do we might be able to return.  However,
     if the user asked us to wait, and there are pending changes,
     then we have to do the work anyway because we must follow the
     pending change.  */
  if (p->may_cache == may_cache && p->copy_strategy == copy_strategy
      && ! (p->attribute_requests && wait))
    {
      pthread_mutex_unlock (&p->interlock);
      return;
    }

  p->may_cache = may_cache;
  p->copy_strategy = copy_strategy;
  
  if (p->pager_state == NOTINIT)
    {
      pthread_mutex_unlock (&p->interlock);
      return;
    }

  /* Snapshot the control under interlock so a takeover cannot
     redirect the unlocked RPC below to the successor.  */
  control = p->memobjcntl;

  if (wait)
    {
      my_generation = p->incarnation;
      for (ar = p->attribute_requests; ar; ar = ar->next)
	if (ar->may_cache == may_cache 
	    && ar->copy_strategy == copy_strategy)
	  {
	    if (ar->generation != my_generation)
	      {
		/* Reused dead entry: restamp so our completion
		   matches; dead waiters exit on their check.  */
		ar->generation = my_generation;
	      }
	    ar->attrs_pending++;
	    ar->threads_waiting++;
	    break;
	  }
      if (!ar)
	{
	  ar = malloc (sizeof (struct attribute_request));
	  assert_backtrace (ar);
	  ar->may_cache = may_cache;
	  ar->copy_strategy = copy_strategy;
	  ar->generation = my_generation;
	  ar->attrs_pending = 1;
	  ar->threads_waiting = 1;
	  ar->next = p->attribute_requests;
	  if (ar->next)
	    ar->next->prevp = &ar->next;
	  ar->prevp = &p->attribute_requests;
	  p->attribute_requests = ar;
	}
    }      

  /* The stored reference can go as soon as the interlock is released,
     and another port can get the name.  Hold one for the call; if the
     kernel object is dead by then the RPC simply fails.  */
  kr = mach_port_mod_refs (mach_task_self (), control,
			   MACH_PORT_RIGHT_SEND, 1);
  pthread_mutex_unlock (&p->interlock);
  if (! kr)
    {
      kr = memory_object_change_attributes (control, may_cache,
					    copy_strategy,
					    wait ? p->port.port_right
					    : MACH_PORT_NULL);
      mach_port_deallocate (mach_task_self (), control);
    }

  if (wait)
    {
      pthread_mutex_lock (&p->interlock);

      /* A failed RPC sends no completion; undo our registration.
	 Guard on the snapshot control as well as the generation:
	 a takeover that released our entry's ref and a successor
	 that restamped the entry back to current would otherwise
	 let this decrement steal the successor's pending count. */
      if (kr && control == p->memobjcntl
	  && ar->generation == my_generation
	  && p->incarnation == my_generation && ar->attrs_pending > 0)
	{
	  if (!--ar->attrs_pending)
	    pthread_cond_broadcast (&p->wakeup);
	}

      /* A free or shutdown bumps the generation and broadcasts. */
      while (ar->generation == my_generation
	     && p->incarnation == my_generation
	     && ar->attrs_pending)
	pthread_cond_wait (&p->wakeup, &p->interlock);

      if (! --ar->threads_waiting)
	{
	  *ar->prevp = ar->next;
	  if (ar->next)
	    ar->next->prevp = ar->prevp;
	  free (ar);
	}

      pthread_mutex_unlock (&p->interlock);
    }
}
