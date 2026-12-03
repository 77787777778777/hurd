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

error_t
ports_inhibit_port_rpcs (void *portstruct)
{
  error_t err = 0;
  struct port_info *pi = portstruct;

  pthread_mutex_lock (&_ports_lock);

  if (pi->flags & (PORT_INHIBITED | PORT_INHIBIT_WAIT))
    err = EBUSY;
  else
    {
      struct rpc_info *rpc;
      struct rpc_info *this_rpc = 0;
      thread_t self = hurd_thread_self ();
      struct _ports_cancel_batch batch = { .cap = _PORTS_CANCEL_BATCH };

      for (rpc = pi->current_rpcs; rpc; rpc = rpc->next)
	{
	  /* Avoid cancelling the calling thread.  */
	  if (rpc->thread == self)
	    this_rpc = rpc;
	  else
	    _ports_cancel_batch_add (&batch, rpc->thread);
	}

      /* Block new RPCs while _ports_lock is dropped for the cancels,
	 then cancel outside the lock; see ports_interrupt_rpcs.  */
      pi->flags |= PORT_INHIBIT_WAIT;
      pthread_mutex_unlock (&_ports_lock);
      _ports_cancel_batch_run (&batch);
      pthread_mutex_lock (&_ports_lock);

      /* The cancel window may have ended our own RPC; re-find it so
	 the drain check below never dereferences a stale rpc_info.  */
      this_rpc = 0;
      for (rpc = pi->current_rpcs; rpc; rpc = rpc->next)
	if (rpc->thread == self)
	  {
	    this_rpc = rpc;
	    break;
	  }

      while (pi->current_rpcs
	     /* If this thread's RPC is the only one left, it doesn't count. */
	     && !(pi->current_rpcs == this_rpc && ! this_rpc->next))
	{
	  if (pthread_hurd_cond_wait_np (&_ports_block, &_ports_lock))
	    /* We got cancelled.  */
	    {
	      err = EINTR;
	      break;
	    }
	}

      pi->flags &= ~PORT_INHIBIT_WAIT;
      pthread_cond_broadcast (&_ports_block);
      if (! err)
	pi->flags |= PORT_INHIBITED;
    }

  pthread_mutex_unlock (&_ports_lock);

  return err;
}
