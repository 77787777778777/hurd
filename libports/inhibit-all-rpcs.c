/*
   Copyright (C) 1995, 1996, 2000 Free Software Foundation, Inc.
   Written by Michael I. Bushnell.

   This file is part of the GNU Hurd.

   The GNU Hurd is free software; you can redistribute it and/or
   modify it under the terms of the GNU General Public License as
   published by the Free Software Foundation; either version 2, or (at
   your option) any later version.

   The GNU Hurd is distributed in the hope that it will be useful, but
   WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
   General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with this program; if not, write to the Free Software
   Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA. */

#include "ports.h"
#include <hurd.h>
#include <hurd/ihash.h>

error_t
ports_inhibit_all_rpcs (void)
{
  error_t err = 0;

  pthread_mutex_lock (&_ports_lock);

  if (_ports_flags & (_PORTS_INHIBITED | _PORTS_INHIBIT_WAIT))
    err = EBUSY;
  else
    {
      int this_one = 0;
      thread_t self = hurd_thread_self ();
      struct _ports_cancel_batch batch = { .cap = _PORTS_CANCEL_BATCH };

      pthread_rwlock_rdlock (&_ports_htable_lock);
      HURD_IHASH_ITERATE (&_ports_htable, portstruct)
	{
	  struct rpc_info *rpc;
	  struct port_info *pi = portstruct;

	  for (rpc = pi->current_rpcs; rpc; rpc = rpc->next)
	    {
	      /* Avoid cancelling the calling thread if it's currently
		 handling a RPC.  */
	      if (rpc->thread == self)
		this_one = 1;
	      else
		_ports_cancel_batch_add (&batch, rpc->thread);
	    }
	}
      pthread_rwlock_unlock (&_ports_htable_lock);

      /* Block new RPCs while _ports_lock is dropped for the cancels
		 (begin_rpc blocks on _ports_block while the WAIT flag is
		 set), then cancel outside the lock; see ports_interrupt_rpcs.  */
      _ports_flags |= _PORTS_INHIBIT_WAIT;
      pthread_mutex_unlock (&_ports_lock);
      _ports_cancel_batch_run (&batch);
      pthread_mutex_lock (&_ports_lock);

      while (_ports_total_rpcs > this_one)
	{
	  if (pthread_hurd_cond_wait_np (&_ports_block, &_ports_lock))
	    /* We got cancelled.  */
	    {
	      err = EINTR;
	      break;
	    }
	}

      _ports_flags &= ~_PORTS_INHIBIT_WAIT;
      /* Wake begin_rpc waiters that blocked on the transient WAIT flag
	 so they re-evaluate INHIBITED instead of sleeping until some
	 later broadcast.  */
      pthread_cond_broadcast (&_ports_block);
      if (! err)
	_ports_flags |= _PORTS_INHIBITED;
    }

  pthread_mutex_unlock (&_ports_lock);

  return err;
}
