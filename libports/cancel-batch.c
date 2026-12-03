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

void
_ports_cancel_batch_add (struct _ports_cancel_batch *batch, thread_t thread)
{
  thread_t *cur = batch->threads ? batch->threads : batch->stack;

  if (batch->count == batch->cap)
    {
      unsigned ncap = batch->cap ? batch->cap * 2 : _PORTS_CANCEL_BATCH;
      thread_t *nt = malloc (ncap * sizeof *nt);

      if (! nt)
	/* Drop this cancel rather than fail: the RPC is not lost, it
	   just drains at its own pace like an uncancelled one.  */
	return;
      memcpy (nt, cur, batch->count * sizeof *nt);
      free (batch->threads);
      batch->threads = nt;
      batch->cap = ncap;
      cur = nt;
    }
  cur[batch->count++] = thread;
}

void
_ports_cancel_batch_run (struct _ports_cancel_batch *batch)
{
  thread_t *cur = batch->threads ? batch->threads : batch->stack;
  unsigned i;

  for (i = 0; i < batch->count; i++)
    hurd_thread_cancel (cur[i]);

  free (batch->threads);
  batch->threads = 0;
  batch->count = 0;
  batch->cap = 0;
}
