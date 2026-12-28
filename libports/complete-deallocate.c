/* 
   Copyright (C) 1995, 1996 Free Software Foundation, Inc.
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
#include "port-head.h"
#include <assert-backtrace.h>
#include <hurd/ihash.h>

void
_ports_complete_deallocate (struct port_info *pi)
{
  int at_once = 0;

  assert_backtrace ((pi->flags & PORT_HAS_SENDRIGHTS) == 0);

  if (MACH_PORT_VALID (pi->port_right))
    {
      struct references result;
      mach_port_t port_right = pi->port_right;
      error_t err;

      /* Every htable mutation in libports happens under _ports_lock
         (destroy-right, claim-right, reallocate-*, transfer-right,
         create-internal, import-port), so taking it first serializes
         this teardown against all other removers and closes the window
         this file used to have between the entry removals and the
         clearing of pi->port_right - the window in which a twin passed
         its MACH_PORT_VALID test and removed the already-tombstoned
         entries.
         That clears the 1995 property of upstream d76e2577 (clear
         PI->port_right before releasing _ports_lock) lost in 78343e97
         (lock-less refcounting) and b2ae574d (global hash table).  The
         htable wrlock nests inside _ports_lock, the order
         create-internal.c and destroy-right.c already use.  */
      pthread_mutex_lock (&_ports_lock);
      pthread_rwlock_wrlock (&_ports_htable_lock);
      refcounts_references (&pi->refcounts, &result);
      if (result.hard > 0 || result.weak > 1)
        {
          /* A reference was reacquired through a hash table lookup.
             It's fine, we didn't touch anything yet.  */
          pthread_rwlock_unlock (&_ports_htable_lock);
          pthread_mutex_unlock (&_ports_lock);
          return;
        }

      /* With all mutations serialized by _ports_lock this can only
         happen if a remover ran without it; let the remover that owns
         the teardown proceed.  This replaces libihash's locp_remove
         abort, which wedged the whole server: with every thread
         blocked, abort()'s msg_sig_post has no receiving thread, so
         abort() never completes and the server stays alive holding the
         htable wrlock.  */
      if (! hurd_ihash_value_valid (*pi->ports_htable_entry))
        {
          pthread_rwlock_unlock (&_ports_htable_lock);
          pthread_mutex_unlock (&_ports_lock);
          return;
        }

      hurd_ihash_locp_remove (&_ports_htable, pi->ports_htable_entry);
      hurd_ihash_locp_remove (&pi->bucket->htable, pi->hentry);
      /* Drop the reference held by the hash tables.  */
      refcounts_deref_weak (&pi->refcounts, &result);
      pthread_rwlock_unlock (&_ports_htable_lock);

      /* Clear the port right and account the bucket/class while still
         holding _ports_lock, so no concurrent remover can observe a
         stale valid port_right; the port_right-less path below needs
         the same critical section for its accounting.  */
      pi->port_right = MACH_PORT_NULL;
      pi->bucket->count--;
      pi->class->count--;
      pthread_mutex_unlock (&_ports_lock);

      /* A thread may have received a message and not yet looked at its
	 payload, which is PI.  It cannot if nobody can send another message,
	 none is queued, and a reference has been taken for every message
	 which the kernel has handed out.  The kernel reports the three
	 numbers in one piece, so a message which is being received is either
	 still a right or already counted.  */
      mach_port_status_t status;
      struct port_head *head = _ports_head (pi);
      if (! __atomic_load_n (&head->uncounted, __ATOMIC_ACQUIRE)
	  && ! mach_port_get_receive_status (mach_task_self (), port_right,
					     &status))
	at_once = (! status.mps_srights
		   && status.mps_sorights == 0
		   && status.mps_msgcount == 0
		   && status.mps_seqno == __atomic_load_n (&head->looked_up,
							   __ATOMIC_ACQUIRE));
      if (at_once)
	{
	  /* A thread can have taken its reference since the references
	     were looked at above, and counted its message since then.  It
	     took the reference first, so it can be seen now.  */
	  refcounts_references (&pi->refcounts, &result);
	  at_once = result.hard == 0 && result.weak == 0;
	}

      /* The RPC stays outside _ports_lock: holding it across a
         msg_send can deadlock the server.  */
      err = mach_port_mod_refs (mach_task_self (), port_right,
				MACH_PORT_RIGHT_RECEIVE, -1);
      assert_perror_backtrace (err);
    }
  else
    {
      /* The receive right is already gone (claim_right took it, or
         destroy_right destroyed it), so there is nothing in the hash
         tables and no mod_refs to do; only the accounting and the
         teardown below remain.  */
      at_once = (__atomic_load_n (&_ports_head (pi)->uncounted,
				  __ATOMIC_ACQUIRE) == PORTS_UNNAMED);
      pthread_mutex_lock (&_ports_lock);
      pi->bucket->count--;
      pi->class->count--;
      pthread_mutex_unlock (&_ports_lock);
    }

  if (pi->class->clean_routine)
    (*pi->class->clean_routine)(pi);
  
  assert_backtrace (pi->current_rpcs == NULL);

  if (at_once)
    free (_ports_head (pi));
  else
    _ports_port_free_deferred (pi);
}
