/* Implementation of memory_object_data_return for pager library
   Copyright (C) 1994,95,96,99,2000,02 Free Software Foundation, Inc.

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
#include <string.h>
#include <assert-backtrace.h>

/* Whether the write this thread is doing leaves the pages resident.  */
static __thread int write_keeps_page;

/* Release a received data buffer that this handler owns.  The demuxer
   no longer destroys OOL memory because pages resupplied with
   memory_object_data_supply are transferred individually, so callers
   must use this only before any page of the buffer has been supplied
   or individually munmapped.  OOL buffers are page mappings; round up
   in case a descriptor's length is not page aligned.  */
static void
release_data_mapping (pointer_t data, vm_size_t length)
{
  if (data != 0 && length != 0)
    {
      vm_size_t rounded = (length + __vm_page_size - 1)
	& ~(__vm_page_size - 1);
      munmap ((void *) data, rounded);
    }
}

int
pager_write_keeps_page (void)
{
  return write_keeps_page;
}

/* Worker function used by _pager_S_memory_object_data_return.  Its
   arguments match that handler; INITIALIZING is left from the
   historical data_initialize path, which libpager no longer has.  */
kern_return_t
_pager_do_write_request (struct pager *p,
			 mach_port_t control,
			 vm_offset_t offset,
			 pointer_t data,
			 vm_size_t length,
			 int dirty,
			 int kcopy,
			 int initializing)
{
  short *pm_entries;
  int npages, i;
  char *notified;
  error_t *pagerrs;
  struct lock_request *lr;
  struct lock_list {struct lock_request *lr;
		    struct lock_list *next;} *lock_list, *ll;
  int wakeup;
  unsigned omitdata = 0;

  if (!p
      || p->port.class != _pager_class)
    {
      release_data_mapping (data, length);
      return EOPNOTSUPP;
    }

  /* Acquire the right to meddle with the pagemap */
  pthread_mutex_lock (&p->interlock);

  /* A return for a dead incarnation is expected after a
     takeover (see object-terminate.c): the stored control is the
     successor's, or there is none.  Drop silently rather than
     writing into the successor's pagemap; by name alone a stale
     return is indistinguishable from a bogus port, and the right
     action is the same.  Only a bogus length/offset on the live
     object is worth reporting.  */
  if (p->pager_state != NORMAL || control != p->memobjcntl)
    {
      release_data_mapping (data, length);
      goto release_out;
    }
  if (length % __vm_page_size)
    {
      printf ("incg data return: bad length size %lu\n",
		(unsigned long)length);
      release_data_mapping (data, length);
      goto release_out;
    }
  if (offset % __vm_page_size)
    {
      printf ("incg data return: misaligned request\n");
      release_data_mapping (data, length);
      goto release_out;
    }
  npages = length / __vm_page_size;
  pagerrs = alloca (npages * sizeof (error_t));

  notified = alloca (npages * (sizeof *notified));
#ifndef NDEBUG
  memset (notified, -1, npages * (sizeof *notified));
#endif

  _pager_block_termination (p);	/* until we are done with the pagemap
				   when the write completes. */

  _pager_pagemap_resize (p, offset + length);

  pm_entries = &p->pagemap[offset / __vm_page_size];

  if (! dirty)
    {
      munmap ((void *) data, length);
      if (!kcopy) {
        /* Prepare notified array.  */
        for (i = 0; i < npages; i++)
          notified[i] = (p->notify_on_evict
                         && ! (pm_entries[i] & PM_PAGEINWAIT));

        goto notify;
      }
      else {
        _pager_allow_termination (p);
        goto release_out;
      }
    }

  /* Make sure there are no other in-progress writes for any of these
     pages before we begin.  This imposes a little more serialization
     than we really have to require (because *all* future writes on
     this object are going to wait for seqno while we wait for the
     previous write), but the case is relatively infrequent.  */
  /* XXX: Is this still needed?  */
 retry:
  /* Another request which ran while we waited below may have grown the map,
     and reallocarray may have moved it: look the entries up where the map is
     now.  */
  pm_entries = &p->pagemap[offset / __vm_page_size];
  for (i = 0; i < npages; i++)
    if (pm_entries[i] & PM_PAGINGOUT)
      {
	pm_entries[i] |= PM_WRITEWAIT;
	pthread_cond_wait (&p->wakeup, &p->interlock);
	goto retry;
      }

  /* Mark these pages as being paged out.  */
  if (initializing)
    {
      assert_backtrace (npages < 32);
      for (i = 0; i < npages; i++)
	{
	  if (pm_entries[i] & PM_INIT)
	    omitdata |= 1U << i;
	  else
	    pm_entries[i] |= PM_PAGINGOUT | PM_INIT;
	}
    }
  else
    for (i = 0; i < npages; i++)
      pm_entries[i] |= PM_PAGINGOUT | PM_INIT;

  /* If this write occurs while a lock is pending, record
     it.  We have to keep this list because a lock request
     might come in while we do the I/O; in that case there
     would be a new entry on p->lock_requests and we must
     make sure we don't decrement it.  So we have to keep
     track independently of which lock requests we incremented. */
  lock_list = 0;
  for (lr = p->lock_requests; lr; lr = lr->next)
    if (offset < lr->end && offset + length >= lr->start)
      {
	ll = alloca (sizeof (struct lock_list));
	ll->lr = lr;
	ll->next = lock_list;
	lock_list = ll;
	lr->pending_writes++;
      }

  /* Let someone else in. */
  pthread_mutex_unlock (&p->interlock);

  write_keeps_page = kcopy;
  int i_page = 0;
  while (i_page < npages)
    {
      if (omitdata & (1U << i_page))
	{
	  i_page++;
	  continue;
	}

      /* Find maximal contiguous run [i_page, j_page) with no omitdata.  */
      int j_page = i_page + 1;
      while (j_page < npages && ! (omitdata & (1U << j_page)))
	j_page++;

      vm_offset_t run_off = offset + (vm_page_size * i_page);
      vm_address_t run_ptr = data + (vm_page_size * i_page);
      vm_size_t run_len = vm_page_size * (j_page - i_page);

      vm_size_t wrote = 0;

      /* Attempt bulk write.  */
      error_t berr = pager_write_pages (p->upi, run_off, run_ptr,
					run_len, &wrote);

      /* How many pages did bulk actually complete? (only if not EOPNOTSUPP) */
      int pages_done = 0;
      if (berr != EOPNOTSUPP)
	{
	  if (wrote > run_len)
	    wrote = run_len;
	  wrote -= (wrote % vm_page_size);
	  pages_done = wrote / vm_page_size;
	}

      /* Mark successful prefix (if any).  */
      for (int k = 0; k < pages_done; k++)
	pagerrs[i_page + k] = 0;

      /* Per-page the remaining suffix of the run, or the
	 whole run if unsupported.  */
      for (int k = i_page + pages_done; k < j_page; k++)
	  pagerrs[k] = pager_write_page (p->upi,
					 offset + (vm_page_size * k),
					 data + (vm_page_size * k));

      i_page = j_page;
    }
  write_keeps_page = 0;


  /* Acquire the right to meddle with the pagemap */
  pthread_mutex_lock (&p->interlock);
  _pager_pagemap_resize (p, offset + length);
  pm_entries = &p->pagemap[offset / __vm_page_size];

  wakeup = 0;
  for (i = 0; i < npages; i++)
    {
      if (omitdata & (1U << i))
	{
	  /* This page's data is discarded; its OOL mapping is still
	     ours to release.  */
	  munmap ((void *) (data + (vm_page_size * i)), vm_page_size);
	  notified[i] = 0;
	  continue;
	}

      if (pm_entries[i] & PM_WRITEWAIT)
	wakeup = 1;

      if (pagerrs[i] && ! (pm_entries[i] & PM_PAGEINWAIT))
	/* The only thing we can do here is mark the page, and give
	   errors from now on when it is to be read.  This is
	   imperfect, because if all users go away, the pagemap will
	   be freed, and this information lost.  Oh well.  It's still
	   better than Un*x.  Of course, if we are about to hand this
	   data to the kernel, the error isn't a problem, hence the
	   check for pageinwait.  */
	pm_entries[i] |= PM_INVALID;

      if (pm_entries[i] & PM_PAGEINWAIT)
	{
	  /* Validated control, not p->memobjcntl (see data-request.c). */
	  memory_object_data_supply (control,
				     offset + (vm_page_size * i),
				     data + (vm_page_size * i),
				     vm_page_size, 1,
				     VM_PROT_NONE, 0, MACH_PORT_NULL);
	  notified[i] = 0;
	}
      else
	{
	  munmap ((void *) (data + (vm_page_size * i)),
		  vm_page_size);
	  notified[i] = (! kcopy && p->notify_on_evict);
	  if (! kcopy)
	    pm_entries[i] &= ~PM_INCORE;
	}

      pm_entries[i] &= ~(PM_PAGINGOUT | PM_PAGEINWAIT | PM_WRITEWAIT);
    }

  /* Remember the first failed page inside each overlapping lock
     request's range, so a synchronous caller (syncfs) learns that
     its data did not reach the backing store instead of believing
     a clean return.  That includes a request registered while the
     write ran: it waits for this write too.  Pages are only marked
     PM_INVALID for later readers otherwise; nothing told the syncer.
     Only pages within
     [lr->start, lr->end) count: the kernel may batch adjacent ranges
     into one writeback, and a sync of one range must not inherit
     another range's failure.  Backend errors here are raw Mach /
     errno codes from pager_write_page(s), unlike the normalized
     ENOSPC/EIO/EDQUOT set _pager_page_errors[] reports to readers;
     normalize the same way so sync callers get a usable errno. */
  for (lr = p->lock_requests; lr; lr = lr->next)
    if (!lr->error && lr->generation == p->incarnation)
      for (i = 0; i < npages; i++)
	{
	  vm_offset_t page_off = offset + i * vm_page_size;

	  if (pagerrs[i] && !(omitdata & (1U << i))
	      && page_off >= lr->start && page_off < lr->end)
	    {
	      switch (pagerrs[i])
		{
		case ENOSPC:
		case EDQUOT:
		  lr->error = pagerrs[i];
		  break;
		default:
		  lr->error = EIO;
		  break;
		}
	      break;
	    }
	}

  for (ll = lock_list; ll; ll = ll->next)
    {
      /* Clamp at zero: an incarnation takeover may have zeroed
	 the counters while this write was in flight (the noterm
	 waits added to those paths should prevent it, but a
	 negative count would strand every later waiter that
	 coalesces onto this stale entry).  Treat <= 0 as done. */
      if (ll->lr->pending_writes > 0)
	ll->lr->pending_writes--;
      if (ll->lr->pending_writes <= 0 && ll->lr->locks_pending <= 0)
	wakeup = 1;
    }

  if (wakeup)
    pthread_cond_broadcast (&p->wakeup);

 notify:
  /* Keep holding noterm across the notify tail: the pagemap is freed
     only after noterm drains, so allowing termination here would let a
     free land between this unlock and the per-page error clear below.
     noterm keeps the map from being freed, but it can still move:
     reallocarray may move it while the interlock is dropped here, so
     the entries are looked up again under the interlock.  The evict
     callback runs unlocked, as before; noterm is released once, at
     the end.  */
  pthread_mutex_unlock (&p->interlock);

  for (i = 0; i < npages; i++)
    {
      assert_backtrace (notified[i] == 0 || notified[i] == 1);
      if (notified[i])
	{
	  /* Do notify user.  */
	  pager_notify_evict (p->upi, offset + (i * vm_page_size));

	  /* Clear any error that is left.  Notification on eviction
	     is used only to change association of page, so any
	     error may no longer be valid.  */
	  pthread_mutex_lock (&p->interlock);
	  short *pm_entry = &p->pagemap[offset / __vm_page_size + i];
	  *pm_entry = SET_PM_ERROR (SET_PM_NEXTERROR (*pm_entry, 0), 0);
	  pthread_mutex_unlock (&p->interlock);
	}
    }

  pthread_mutex_lock (&p->interlock);
  _pager_allow_termination (p);
  pthread_mutex_unlock (&p->interlock);

  return 0;

 release_out:
  pthread_mutex_unlock (&p->interlock);
  return 0;
}

/* Implement pageout call back as described by <mach/memory_object.defs>. */
kern_return_t
_pager_S_memory_object_data_return (struct pager *p,
					 mach_port_t control,
					 vm_offset_t offset,
					 pointer_t data,
					 mach_msg_type_number_t length,
					 int dirty,
					 int kcopy)
{
  return _pager_do_write_request (p, control, offset, data,
				  length, dirty, kcopy, 0);
}
