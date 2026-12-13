/* A data structure to remember modifications to a memory region

   Copyright (C) 1995 Free Software Foundation, Inc.

   This file is part of the GNU Hurd.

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

#include "ext2fs.h"

/* Pending pokes are sorted by offset and coalesced in a flat array
   (no overlaps; offsets page aligned, ends page rounded).  Binary
   search plus neighbour-only merging costs O(log n + merged)
   instead of the old O(n) scan per poke, which went quadratic on
   the shared global pokel under churn.  Merging drops the duplicate
   disk-cache references, so each stored length counts exactly the
   references owed for its range (see the contract below).

   Nothing blocks under the pokel spinlock except the documented
   overflow fallback in pokel_add: allocation/copy for growth and
   merge dereferences (which take disk_cache_lock) all run unlocked,
   since blocking here would burn a CPU in every spinner.

   Refcount contract (disk-cache pokels only): the caller takes one
   extra reference per poked range before poking (via
   disk_cache_block_ref_ptr, or the reference its own
   disk_cache_block_ref gave it); the pokel drops one reference per
   block of each coalesced range on sync, flush, merge or finalize.
   Non-disk pokels carry no references.  */

void
pokel_init (struct pokel *pokel, struct pager *pager, void *image)
{
  pokel->pokes = NULL;
  pokel->n_pokes = 0;
  pokel->cap_pokes = 0;
  pokel->lock = PTHREAD_SPINLOCK_INITIALIZER;
  pokel->pager = pager;
  pokel->image = image;
}

/* Drop one disk-cache reference per block in [BEGIN, END).  Only
   disk-cache pokels carry references; other images skip this. */
static void
poke_deref_range (struct pokel *pokel, vm_offset_t begin, vm_offset_t end)
{
  if (pokel->image != disk_cache)
    return;
  for (vm_offset_t i = begin; i != end; i += block_size)
    _disk_cache_block_deref (disk_cache + i);
}

/* Clean up any state associated with POKEL (but don't free POKEL).
   Pending entries are detached under the lock (as in _pokel_exec)
   and their references dropped unlocked, so a concurrent pokel_add
   racing teardown lands in the fresh empty array instead of the
   freed one.  The caller (node teardown, after pokel_inherit) still
   owns the lifetime guarantee that no new pokes for the dying node
   arrive after finalize returns. */
void
pokel_finalize (struct pokel *pokel)
{
  struct poke *pokes;
  int n;

  pthread_spin_lock (&pokel->lock);
  pokes = pokel->pokes;
  n = pokel->n_pokes;
  pokel->pokes = NULL;
  pokel->n_pokes = 0;
  pokel->cap_pokes = 0;
  pthread_spin_unlock (&pokel->lock);

  /* Dropping pending entries releases their references, as a flush
     would. */
  for (int i = 0; i < n; i++)
    poke_deref_range (pokel, trunc_block (pokes[i].offset),
		      round_block (pokes[i].offset + pokes[i].length));
  free (pokes);
}

/* Grow the poke array to at least NEED entries.  Called with the lock
   held, returns with the lock held.  Allocation runs unlocked so the
   spinlock is never held across a malloc; the copy runs locked (it is
   at most the current entry count, brief beside the malloc), because
   an unlocked copy could read an array a concurrent detach has
   already freed.  A concurrent insert may have grown the array
   meanwhile, in which case the copy is discarded. */
static void
pokel_grow (struct pokel *pokel, int need)
{
  struct poke *new_pokes, *src;
  int new_cap = pokel->cap_pokes ? pokel->cap_pokes : 16;
  int n;

  while (new_cap < need)
    new_cap *= 2;

  pthread_spin_unlock (&pokel->lock);
  new_pokes = malloc (new_cap * sizeof *new_pokes);
  assert_backtrace (new_pokes);
  pthread_spin_lock (&pokel->lock);

  if (pokel->cap_pokes >= need)
    {
      pthread_spin_unlock (&pokel->lock);
      free (new_pokes);
      pthread_spin_lock (&pokel->lock);
      return;
    }

  src = pokel->pokes;
  n = pokel->n_pokes;
  /* A concurrent detach may have emptied the pokel during the malloc
     above, leaving src NULL with n == 0; skip the copy then. */
  if (n > 0)
    memcpy (new_pokes, src, n * sizeof *new_pokes);

  pokel->pokes = new_pokes;
  pokel->cap_pokes = new_cap;
  pthread_spin_unlock (&pokel->lock);
  free (src);
  pthread_spin_lock (&pokel->lock);
}

/* Remember that data here on the disk has been modified. */
void
pokel_add (struct pokel *pokel, void *loc, vm_size_t length)
{
  vm_offset_t offset = trunc_page (loc - pokel->image);
  vm_offset_t end = round_page (loc + length - pokel->image);
  int lo, hi, ins, succ;
  int merged_prev = 0;
  /* Merge-duplicated subranges to dereference after unlock (see
     the file comment).  Successor overlaps are recorded in order
     and folded when they abut; disjoint covered entries leave
     gaps, so the count is bounded only by the number of entries
     merged.  The common case (few spans) stays on the stack;
     overflow spans are dereferenced inline (see below). */
  vm_offset_t dup_begin[4], dup_end[4];
  int n_dup = 0, dup_overflow = 0;

  ext2_debug ("adding %p[%ul] (range 0x%x to 0x%x)", loc, length, offset, end);

  pthread_spin_lock (&pokel->lock);

  if (pokel->n_pokes == pokel->cap_pokes)
    pokel_grow (pokel, pokel->n_pokes + 1);

  /* Binary search for the first entry with offset >= OFFSET.  Entries
     are sorted and non-overlapping, so only the predecessor and the
     successor can overlap the new range. */
  lo = 0;
  hi = pokel->n_pokes;
  while (lo < hi)
    {
      int mid = lo + (hi - lo) / 2;
      if (pokel->pokes[mid].offset < offset)
	lo = mid + 1;
      else
	hi = mid;
    }
  ins = lo;

  /* Merge with the predecessor if it overlaps or abuts.  Its length
     is widened in place; the references for the duplicated part are
     dropped here. */
  if (ins > 0)
    {
      struct poke *prev = &pokel->pokes[ins - 1];
      vm_offset_t prev_end = prev->offset + prev->length;
      if (prev_end >= offset)
	{
	  dup_begin[n_dup] = offset < prev->offset ? prev->offset : offset;
	  dup_end[n_dup] = end < prev_end ? end : prev_end;
	  n_dup++;
	  if (offset < prev->offset)
	    prev->offset = offset;
	  if (end > prev_end)
	    prev->length = end - prev->offset;
	  offset = prev->offset;
	  end = prev->offset + prev->length;
	  ins--;
	  merged_prev = 1;
	}
    }

  /* Merge (and remove) every successor the widened range covers:
     scan first, compact once, so absorbing k entries costs one
     memmove instead of k.  The first successor is the entry after
     the merged predecessor, or the entry at the insertion point
     for a fresh range. */
  succ = merged_prev ? ins + 1 : ins;
  int first_succ = succ;
  while (succ < pokel->n_pokes)
    {
      struct poke *e = &pokel->pokes[succ];
      vm_offset_t e_end = e->offset + e->length;
      if (e->offset > end)
	break;

      /* Record the overlap for deferred dereference, folding
	 into the previous span when they overlap or abut.  Disjoint
	 covered entries leave gaps, so spans can exceed the stack
	 array.  On overflow, flush the deferred spans inline and
	 dereference the rest inline too: mixing deferred spans with
	 later inline dereferences could fold a deferred span across
	 an already-dereferenced range and drop those references
	 twice.  Inline is the old behavior (correct, spin-wasteful)
	 and only the pathological many-disjoint-entries case pays it. */
      {
	vm_offset_t b = offset < e->offset ? e->offset : offset;
	vm_offset_t en = end < e_end ? end : e_end;
	if (dup_overflow)
	  poke_deref_range (pokel, b, en);
	else if (n_dup > 0 && dup_end[n_dup - 1] >= b)
	  {
	    if (en > dup_end[n_dup - 1])
	      dup_end[n_dup - 1] = en;
	    if (b < dup_begin[n_dup - 1])
	      dup_begin[n_dup - 1] = b;
	  }
	else if (n_dup < 4)
	  {
	    dup_begin[n_dup] = b;
	    dup_end[n_dup] = en;
	    n_dup++;
	  }
	else
	  {
	    dup_overflow = 1;
	    for (int i = 0; i < n_dup; i++)
	      poke_deref_range (pokel, dup_begin[i], dup_end[i]);
	    n_dup = 0;
	    poke_deref_range (pokel, b, en);
	  }
      }
      if (e_end > end)
	{
	  end = e_end;
	  if (merged_prev)
	    pokel->pokes[ins].length = end - pokel->pokes[ins].offset;
	}

      succ++;
    }

  if (succ > first_succ)
    {
      memmove (&pokel->pokes[first_succ], &pokel->pokes[succ],
	       (pokel->n_pokes - succ) * sizeof *pokel->pokes);
      pokel->n_pokes -= succ - first_succ;
    }

  if (merged_prev)
    {
      pthread_spin_unlock (&pokel->lock);
      for (int i = 0; i < n_dup; i++)
	poke_deref_range (pokel, dup_begin[i], dup_end[i]);
      return;
    }

  /* A fresh range only needs inserting unless the predecessor (which
     did not overlap the original range, so cannot cover the widened
     one either, except by abutment handled above) covers it.  The
     successor merge above may have widened END past entries that
     were removed; the range lives in [OFFSET, END). */
  if (ins > 0)
    {
      struct poke *prev = &pokel->pokes[ins - 1];
      if (prev->offset <= offset && end <= prev->offset + prev->length)
	{
	  pthread_spin_unlock (&pokel->lock);
	  for (int i = 0; i < n_dup; i++)
	    poke_deref_range (pokel, dup_begin[i], dup_end[i]);
	  return;
	}
    }

  if (pokel->n_pokes == pokel->cap_pokes)
    pokel_grow (pokel, pokel->n_pokes + 1);

  memmove (&pokel->pokes[ins + 1], &pokel->pokes[ins],
	   (pokel->n_pokes - ins) * sizeof *pokel->pokes);
  pokel->pokes[ins].offset = offset;
  pokel->pokes[ins].length = end - offset;
  pokel->n_pokes++;

  pthread_spin_unlock (&pokel->lock);
  for (int i = 0; i < n_dup; i++)
    poke_deref_range (pokel, dup_begin[i], dup_end[i]);
}

/* Detach all pending pokes under the lock, then sync each range to
   the pager if SYNC is set.  Either way drop one disk-cache reference
   per block of each range (disk-cache pokels only).  The live array
   is left empty, so concurrent inserts during the RPC phase are not
   lost: they belong to the next sync, exactly as with the old list
   detach.  The detached array is freed at the end. */
static error_t
_pokel_exec (struct pokel *pokel, int sync, int wait)
{
  struct poke *pokes;
  int n;
  error_t err = 0;

  pthread_spin_lock (&pokel->lock);
  pokes = pokel->pokes;
  n = pokel->n_pokes;
  pokel->pokes = NULL;
  pokel->n_pokes = 0;
  pokel->cap_pokes = 0;
  pthread_spin_unlock (&pokel->lock);

  for (int i = 0; i < n; i++)
    {
      if (sync)
	{
	  error_t serr;

	  ext2_debug ("syncing 0x%lx[%ul]", pokes[i].offset, pokes[i].length);
	  serr = pager_sync_some (pokel->pager, pokes[i].offset,
				  pokes[i].length, wait);
	  if (serr && !err)
	    err = serr;
	}

      poke_deref_range (pokel, trunc_block (pokes[i].offset),
			round_block (pokes[i].offset + pokes[i].length));
    }

  free (pokes);
  return err;
}

/* Sync all the modified pieces of disk */
error_t
pokel_sync (struct pokel *pokel, int wait)
{
  return _pokel_exec (pokel, 1, wait);
}

/* Flush (that is, drop on the ground) all pending pokes in POKEL.  */
void
pokel_flush (struct pokel *pokel)
{
  _pokel_exec (pokel, 0, 0);
}

/* Transfer all regions from FROM to POKEL, which must have the same pager. */
void
pokel_inherit (struct pokel *pokel, struct pokel *from)
{
  struct poke *pokes;
  int n;

  assert_backtrace (pokel->pager == from->pager);
  assert_backtrace (pokel->image == from->image);

  /* Take all pokes from FROM...  */
  pthread_spin_lock (&from->lock);
  pokes = from->pokes;
  n = from->n_pokes;
  from->pokes = NULL;
  from->n_pokes = 0;
  from->cap_pokes = 0;
  pthread_spin_unlock (&from->lock);

  /* ... and re-insert them into POKEL, merging as usual.  The
     disk-cache references travel with the ranges: pokel_add drops
     the references a merge duplicates, exactly as if the caller had
     poked them into POKEL directly.  No pokel lock is held across
     the re-insertion, so there is no lock-order inversion. */
  for (int i = 0; i < n; i++)
    pokel_add (pokel, (char *) pokel->image + pokes[i].offset,
	       pokes[i].length);

  free (pokes);
}
