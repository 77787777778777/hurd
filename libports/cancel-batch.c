/* Cancellation batching for libports, see the comment on
   struct _ports_cancel_batch in ports.h.

   Copyright (C) 2026 Free Software Foundation, Inc.

   This program is free software; you can redistribute it and/or
   modify it under the terms of the GNU General Public License as
   published by the Free Software Foundation; either version 2, or (at
   your option) any later version.

   This program is distributed in the hope that it will be useful, but
   WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
   General Public License for more details. */

#include "ports.h"
#include <string.h>

/* RPCs whose cancel is in flight (marked at batch-add time, unmarked
   when the batch has run).  Guarded by _ports_lock.  ports_end_rpc
   waits on _ports_block while its RPC is on this list, so a cancel
   always lands before the ending RPC clears the thread's
   cancellation flag with hurd_check_cancel -- the ordering the
   under-lock cancels had for free.  Marks are kept here, inside
   libports, so struct rpc_info keeps its ABI.  */
struct _ports_cancel_mark
{
  struct rpc_info *rpc;
  struct _ports_cancel_mark *next;
};

static struct _ports_cancel_mark *_ports_cancel_inflight;

static struct _ports_cancel_mark *
_ports_cancel_find_mark (struct rpc_info *rpc)
{
  struct _ports_cancel_mark *m;

  for (m = _ports_cancel_inflight; m; m = m->next)
    if (m->rpc == rpc)
      return m;
  return 0;
}

void
_ports_cancel_wait_clear (struct rpc_info *rpc)
{
  /* _ports_lock held.  The cond wait releases it while sleeping, so
     the canceller can relock to unmark and broadcast; pager threads
     answering the target's pagein can likewise take _ports_lock.  */
  while (_ports_cancel_find_mark (rpc))
    pthread_hurd_cond_wait_np (&_ports_block, &_ports_lock);
}

void
_ports_cancel_batch_add (struct _ports_cancel_batch *batch,
			 struct rpc_info *rpc)
{
  thread_t *cur = batch->threads ? batch->threads : batch->stack;
  struct rpc_info **curr = batch->rpcs ? batch->rpcs : batch->stack_rpcs;

  if (batch->count == batch->cap)
    {
      unsigned ncap = batch->cap ? batch->cap * 2 : _PORTS_CANCEL_BATCH;
      thread_t *nt = malloc (ncap * sizeof *nt);
      struct rpc_info **nr = malloc (ncap * sizeof *nr);

      if (! nt || ! nr)
	{
	  /* Drop this cancel rather than fail: the RPC is not lost, it
	     just drains at its own pace like an uncancelled one.  */
	  free (nt);
	  free (nr);
	  return;
	}
      memcpy (nt, cur, batch->count * sizeof *nt);
      memcpy (nr, curr, batch->count * sizeof *nr);
      free (batch->threads);
      free (batch->rpcs);
      batch->threads = nt;
      batch->rpcs = nr;
      batch->cap = ncap;
      cur = nt;
      curr = nr;
    }

  /* Mark the RPC cancel-in-flight before the caller drops _ports_lock. */
  {
    struct _ports_cancel_mark *m = malloc (sizeof *m);

    if (m)
      {
	m->rpc = rpc;
	m->next = _ports_cancel_inflight;
	_ports_cancel_inflight = m;
      }
    /* On ENOMEM the RPC is unmarked: its cancel may then race its
       end, as before this marking existed.  The cancel itself is
       still issued below.  */
  }

  cur[batch->count] = rpc->thread;
  curr[batch->count] = rpc;
  batch->count++;
}

void
_ports_cancel_batch_run (struct _ports_cancel_batch *batch)
{
  thread_t *cur = batch->threads ? batch->threads : batch->stack;
  struct rpc_info **curr = batch->rpcs ? batch->rpcs : batch->stack_rpcs;
  unsigned i;

  for (i = 0; i < batch->count; i++)
    hurd_thread_cancel (cur[i]);

  /* All cancels have landed (or failed harmlessly): unmark under
     _ports_lock and wake any ports_end_rpc waiting on a mark.  A
     thread whose RPC was marked may be parked in
     _ports_cancel_wait_clear; it rechecks under the lock.  */
  pthread_mutex_lock (&_ports_lock);
  for (i = 0; i < batch->count; i++)
    {
      struct _ports_cancel_mark **mp;

      for (mp = &_ports_cancel_inflight; *mp; mp = &(*mp)->next)
	if ((*mp)->rpc == curr[i])
	  {
	    struct _ports_cancel_mark *dead = *mp;
	    *mp = dead->next;
	    free (dead);
	    break;
	  }
    }
  pthread_cond_broadcast (&_ports_block);
  pthread_mutex_unlock (&_ports_lock);

  free (batch->threads);
  free (batch->rpcs);
  batch->threads = 0;
  batch->rpcs = 0;
  batch->count = 0;
  batch->cap = 0;
}
