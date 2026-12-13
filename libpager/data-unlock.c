/* Implementation of memory_object_data_unlock for pager library
   Copyright (C) 1994,95,2002 Free Software Foundation, Inc.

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

/* Implement kernel requests for access as described in
   <mach/memory_object.defs>. */
kern_return_t
_pager_S_memory_object_data_unlock (struct pager *p,
					 mach_port_t control,
					 vm_offset_t offset,
					 vm_size_t length,
					 vm_prot_t access)
{
  volatile int err;

  if (!p
      || p->port.class != _pager_class)
    return EOPNOTSUPP;

  /* As in data-request.c: validate locked, then hold noterm
     across the callback and pagemap mark so a takeover cannot
     free the pagemap under us. */
  pthread_mutex_lock (&p->interlock);

  /* Stale unlock for a dead incarnation (takeover, see
     data-return.c): drop silently.  */
  if (p->pager_state != NORMAL || control != p->memobjcntl)
    goto release_out;
  _pager_block_termination (p);
  /* The only thing we ever block is writes */
  if ((access & VM_PROT_WRITE) == 0)
    {
      printf ("incg data unlock: not unlock writes\n");
      goto allow_release_out;
    }
  if (offset % __vm_page_size)
    {
      printf ("incg data unlock: misaligned request\n");
      goto allow_release_out;
    }
  if (length != __vm_page_size)
    {
      printf ("incg data unlock: bad length size %lu\n",
		(unsigned long)length);
      goto allow_release_out;
    }

  /* Run the callback and the lock request unlocked, as in
     data-request.c: noterm still pins the pagemap, so a takeover
     cannot free it under the mark below, and neither operation
     may sleep or RPC while holding interlock.  _pager_lock_object
     takes interlock itself, so calling it locked self-deadlocks. */
  pthread_mutex_unlock (&p->interlock);

  err = pager_unlock_page (p->upi, offset);

  if (!err)
    /* We can go ahead and release the lock.  */
    _pager_lock_object (p, offset, length, MEMORY_OBJECT_RETURN_NONE, 0,
			VM_PROT_NONE, 0);
  else
    {
      /* Flush the page, and set a bit so that m_o_data_request knows
	 to issue an error.  */
      _pager_lock_object (p, offset, length, MEMORY_OBJECT_RETURN_NONE, 1,
			  VM_PROT_WRITE, 0);
      pthread_mutex_lock (&p->interlock);
      _pager_mark_next_request_error (p, offset, length, err);
      _pager_allow_termination (p);
      pthread_mutex_unlock (&p->interlock);
      return 0;
    }
  pthread_mutex_lock (&p->interlock);
 allow_release_out:
  _pager_allow_termination (p);
 release_out:
  pthread_mutex_unlock (&p->interlock);
  return 0;
}
