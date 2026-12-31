/* Private data for pager library.
   Copyright (C) 1994-1997, 1999, 2000, 2011 Free Software Foundation, Inc.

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

#ifndef _LIBPAGER_PRIV_H
#define _LIBPAGER_PRIV_H

#include <mach.h>
#include <hurd.h>
#include <sys/mman.h>
#include <pthread.h>
#include "pager.h"
#include <hurd/ports.h>

/* The kernel sends memory_object_init out of sequence with
   memory_object_terminate: it kills an object (and thus its
   control/name rights) when the last reference drops, and queues
   terminate asynchronously; a remap of the same pager port can
   therefore send a new init before the old terminate is processed.
   Dropping that init leaves the new object not-ready forever (its
   faults wait on PAGER_READY).  The init handler takes over
   immediately (it does not queue for replay: queued rights can die
   before the replay runs).  See object-init.c for the
   counted-ownership invariant on the stored control/name rights. */

struct pager
{
  struct port_info port;
  struct user_pager_info *upi;

  enum
    {
      NOTINIT,			/* before memory_object_init */
      NORMAL,			/* while running */
      SHUTDOWN,			/* ignore all further requests */
    } pager_state;

  pthread_mutex_t interlock;
  pthread_cond_t wakeup;

  struct lock_request *lock_requests; /* pending lock requests */
  struct attribute_request *attribute_requests; /* pending attr requests */

  boolean_t may_cache;
  memory_object_copy_strategy_t copy_strategy;
  boolean_t notify_on_evict;

  /* Interface ports */
  memory_object_control_t memobjcntl;
  memory_object_name_t memobjname;

  /* The sequence number of the next message of the port to be queued, under
     the request queue's lock (see demuxer.c).  */
  mach_port_seqno_t next_seqno;

  int noterm;			/* number of threads blocking termination */

  int termwaiting:1;

  /* Bumped by _pager_free_structure; lock waiters stamp their
     registration generation (see struct lock_request below) so a
     free racing their wait wakes them promptly.  */
  unsigned incarnation;

  /* The incarnation the kernel last ended with memory_object_terminate,
     or ~0 if it has ended none.  */
  unsigned terminated;

  short *pagemap;
  vm_size_t pagemapsize;	/* number of elements in PAGEMAP */
};

struct lock_request
{
  struct lock_request *next, **prevp;
  vm_address_t start, end;
  int pending_writes;
  int locks_pending;
  int threads_waiting;
  /* First writeback error seen by a write overlapping this request,
     or 0.  _pager_do_write_request records it while holding
     interlock; a waiting _pager_lock_object returns it. */
  error_t error;
  /* Incarnation generation when this entry was last registered by a
     _pager_lock_object waiter.  _pager_free_structure bumps the
     pager generation, so waiters compare against that (not this
     field) to exit their wait promptly; a successor registration
     restamps this field, so reused entries do not look like the
     dead incarnation.  */
  unsigned generation;
};

struct attribute_request
{
  struct attribute_request *next, **prevp;
  boolean_t may_cache;
  memory_object_copy_strategy_t copy_strategy;
  int threads_waiting;
  int attrs_pending;
  /* Generation of the last registration (as in lock_request):
     change_completed has no control port to match on, so stale
     completions are recognized by generation mismatch.  */
  unsigned generation;
};

enum page_errors
{
  PAGE_NOERR,
  PAGE_ENOSPC,
  PAGE_EIO,
  PAGE_EDQUOT,
};

extern int _pager_page_errors[];

/* Pagemap format */
/* These are binary state bits */
#define PM_WRITEWAIT  0x0200	/* queue wakeup once write is done */
#define PM_INIT       0x0100    /* data has been written */
#define PM_INCORE     0x0080	/* kernel might have a copy */
#define PM_PAGINGOUT  0x0040	/* being written to disk */
#define PM_PAGEINWAIT 0x0020	/* provide data back when write done */
#define PM_INVALID    0x0010	/* data on disk is irrevocably wrong */

/* These take values of enum page_errors */

/* Doesn't belong here; this is the error that should have been passed
   through m_o_data_error to the user but isn't; this lets internal use
   of the pager know what the error is.  */
#define PM_ERROR(byte) (((byte) & 0xc) >> 2)
#define SET_PM_ERROR(byte,err) (((byte) & ~0xc) | ((err) << 2))

/* Issue this error on next data_request, but only if it asks for
   write access.  */
#define PM_NEXTERROR(byte) ((byte) & 0x3)
#define SET_PM_NEXTERROR(byte,err) (((byte) & ~0x3) | (err))

extern struct port_class *_pager_class;

/* Why the most recent pager lookup returned NULL, tracked per thread
   so a handler can tell a torn-down pager port from a bogus payload.
   The queue records whether the request was received on a pager port:
   the request keeps the memory which the payload names, but a worker's
   lookup finds nothing there once the receive right is gone.  */
enum pager_lookup_failure
{
  PAGER_LOOKUP_OK,
  PAGER_LOOKUP_TORN_DOWN,	/* pager port was torn down after enqueue */
  PAGER_LOOKUP_INVALID,		/* payload did not name a pager port */
};

extern __thread enum pager_lookup_failure _pager_lookup_failure;
extern __thread int _pager_request_from_pager_port;


void _pager_block_termination (struct pager *);
void _pager_allow_termination (struct pager *);
error_t _pager_pagemap_resize (struct pager *, vm_address_t);
void _pager_mark_next_request_error (struct pager *, vm_address_t,
				     vm_size_t, error_t);
void _pager_mark_object_error (struct pager *, vm_address_t,
			       vm_size_t, error_t);
error_t _pager_lock_object (struct pager *, vm_offset_t, vm_size_t, int, int,
			     vm_prot_t, int);
void _pager_free_structure (struct pager *);
void _pager_clean (void *arg);
void _pager_real_dropweak (void *arg);
#endif
