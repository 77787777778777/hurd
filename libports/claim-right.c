/* Take a receive right away from a port
   Copyright (C) 1996, 2001 Free Software Foundation, Inc.
   Written by Michael I. Bushnell, p/BSG.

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
   Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111, USA. */


#include "ports.h"
#include "port-head.h"
#include <assert-backtrace.h>
#include <errno.h>
#include <hurd/ihash.h>

mach_port_t
ports_claim_right (void *portstruct)
{
  error_t err;
  struct port_info *pi = portstruct;
  mach_port_t ret;
  int deref = 0;

  /* Claiming removes the port from both hash tables, so it has to hold
     _ports_lock like every other remover: a destroy_right racing
     between the old lock-less removal and the clearing of
     pi->port_right used to hit the tombstone abort in libihash. */
  pthread_mutex_lock (&_ports_lock);
  _ports_stop_counting (pi);
  ret = pi->port_right;

  if (ret == MACH_PORT_NULL)
    {
      pthread_mutex_unlock (&_ports_lock);
      return ret;
    }

  pthread_rwlock_wrlock (&_ports_htable_lock);
  if (hurd_ihash_value_valid (*pi->ports_htable_entry))
    {
      hurd_ihash_locp_remove (&_ports_htable, pi->ports_htable_entry);
      hurd_ihash_locp_remove (&pi->bucket->htable, pi->hentry);
    }
  else
    {
      /* The entries are already gone (a destroy_right raced us and set
	 port_right to MACH_PORT_DEAD); removing them again would hit
	 libihash's tombstone abort, and the right cannot be moved out
	 any more.  */
    }
  pthread_rwlock_unlock (&_ports_htable_lock);

  pi->port_right = MACH_PORT_NULL;
  if (pi->flags & PORT_HAS_SENDRIGHTS)
    {
      pi->flags &= ~PORT_HAS_SENDRIGHTS;
      deref = 1;
    }
  pthread_mutex_unlock (&_ports_lock);

  if (MACH_PORT_VALID (ret))
    {
      err = mach_port_move_member (mach_task_self (), ret, MACH_PORT_NULL);
      assert_perror_backtrace (err);
    }

  if (deref)
    ports_port_deref (pi);

  return ret;
}
