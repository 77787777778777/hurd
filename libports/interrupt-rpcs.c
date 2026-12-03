/* 
   Copyright (C) 1995, 1996, 1997 Free Software Foundation, Inc.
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

void
ports_interrupt_rpcs (void *portstruct)
{
  struct port_info *pi = portstruct;
  struct rpc_info *rpc;
  thread_t self = hurd_thread_self ();
  struct _ports_cancel_batch batch = { .cap = _PORTS_CANCEL_BATCH };

  pthread_mutex_lock (&_ports_lock);

  for (rpc = pi->current_rpcs; rpc; rpc = rpc->next)
    {
      if (rpc->thread != self)
	{
	  _ports_cancel_batch_add (&batch, rpc->thread);
	  _ports_record_interruption (rpc);
	}
    }

  pthread_mutex_unlock (&_ports_lock);

  /* Cancel with _ports_lock released: hurd_thread_cancel blocks in
     thread_suspend while the target sits in an uninterruptible kernel
     wait, and such a wait (a pagein) is answered by a thread that needs
     _ports_lock, so cancelling under the lock wedges the whole server.  */
  _ports_cancel_batch_run (&batch);
}
