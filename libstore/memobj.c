/* Store backend using a Mach memory object
   Copyright (C) 2001, 2002 Free Software Foundation, Inc.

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
   Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA 02111, USA. */

#include "store.h"
#include <hurd.h>
#include <hurd/sigpreempt.h>
#include <sys/mman.h>
#include <string.h>
#include <assert-backtrace.h>
#include <errno.h>
#include <unistd.h>
#include <stdio.h>

/* Shared with libpager's pager_fault_log (libpager/pager-memcpy.c):
   the report budget and buffer size are duplicated here because this
   library cannot link libpager (boot has no libpager), so the local
   logger below cannot share the definitions.  Keep the values in
   sync by hand. */
#define MEMOBJ_FAULT_LOG_MAX 10
#define MEMOBJ_FAULT_LOG_BUFSIZE 160

/* Report an unexpected fault from signal-handler context: local
   copy of libpager's pager_fault_log (contract: libpager/pager.h),
   duplicated because libstore is linked into `boot`, which does
   not link libpager.  The budget counter is therefore separate
   from libpager's: each library silences its own reports after
   MEMOBJ_FAULT_LOG_MAX. */
static void
memobj_fault_log (unsigned long addr, unsigned int code)
{
  /* Kept in sync with pager_fault_log in libpager/pager-memcpy.c. */
  static int unexpected_faults;
  char buf[MEMOBJ_FAULT_LOG_BUFSIZE];
  int len;

  if (__atomic_add_fetch (&unexpected_faults, 1, __ATOMIC_RELAXED)
      > MEMOBJ_FAULT_LOG_MAX)
    return;

  len = snprintf (buf, sizeof buf,
		  "memobj_copy: fault at %#lx with error %#x,"
		  " reporting EIO\n", addr, code);
  if (len > 0)
    {
      if ((size_t) len >= sizeof buf)
	len = sizeof buf - 1;
      (void) write (STDERR_FILENO, buf, len);
    }
}


/* Return a new store in STORE referring to the memory object MEMOBJ.
   Consumes the send right MEMOBJ.  */
error_t
store_memobj_create (memory_object_t memobj, int flags, size_t block_size,
		     const struct store_run *runs, size_t num_runs,
		     struct store **store)
{
  return _store_create (&store_memobj_class,
			memobj, flags, block_size, runs, num_runs, 0, store);
}


/* This one is pretty easy.  */
static error_t
memobj_map (const struct store *store, vm_prot_t prot, mach_port_t *memobj)
{
  *memobj = store->port;
  return mach_port_mod_refs (mach_task_self (), *memobj,
			     MACH_PORT_RIGHT_SEND, +1);
}


static error_t			/* swiped from libpager's pager_memcpy */
memobj_memcpy (memory_object_t memobj,
	       vm_offset_t offset, void *other, size_t *size,
	       vm_prot_t prot)
{
  vm_address_t window = 0;
  vm_size_t windowsize = 8 * vm_page_size;
  size_t to_copy = *size;
  error_t err;
  /* Offset of the current copy position within its page, lifted out
     of copy() so fault() can subtract it: the window is mapped at
     offset - pageoff, so bytes copied before a fault are
     sigcode - window - pageoff, not sigcode - window. */
  size_t pageoff = 0;

  error_t copy (struct hurd_signal_preemptor *preemptor)
    {
      while (to_copy > 0)
	{
	  pageoff = offset & (vm_page_size - 1);

	  if (window)
	    /* Deallocate the old window.  */
	    munmap ((caddr_t) window, windowsize);

	  /* Map in and copy a standard-sized window, unless that is
	     more than the total left to be copied.  */

	  if (windowsize > pageoff + to_copy)
	    windowsize = pageoff + to_copy;

	  window = 0;
	  err = vm_map (mach_task_self (), &window, windowsize, 0, 1,
			memobj, offset - pageoff, 0,
			prot, prot, VM_INHERIT_NONE);
	  /* Map exhaustion is ENOMEM and bad mapping arguments
	     are EIO, as in pager_memcpy; other codes keep their
	     value.  hurd_catch_signal discards copy's return, so
	     ERR carries the result to memobj_memcpy's caller.  */
	  if (err == KERN_NO_SPACE || err == KERN_RESOURCE_SHORTAGE)
	    err = ENOMEM;
	  else if (err == KERN_INVALID_ADDRESS
		   || err == KERN_PROTECTION_FAILURE
		   || err == KERN_INVALID_ARGUMENT)
	    err = EIO;
	  if (err)
	    return err;

	  /* Realign the fault preemptor for the new mapping
	     window.  Cover the caller's OTHER buffer too (the
	     union interval, as in pager_memcpy): faults there
	     (a bad or concurrently unmapped caller buffer)
	     must fail this copy with EIO via fault() below,
	     not kill the caller (storeio, boot) with an
	     uncaught SIGSEGV.  Addresses in the gap between
	     the two ranges fault the same way.  */
	  {
	    unsigned long wlo = window, whi = window + windowsize;
	    unsigned long olo = (unsigned long) other;
	    unsigned long ocnt = windowsize - pageoff;
	    unsigned long ohi = ocnt > ~0UL - olo ? ~0UL : olo + ocnt;
	    preemptor->first = wlo < olo ? wlo : olo;
	    preemptor->last = whi > ohi ? whi : ohi;
	  }
	  __sync_synchronize();

	  if (prot == VM_PROT_READ)
	    memcpy (other, (const void *) window + pageoff,
		    windowsize - pageoff);
	  else
	    memcpy ((void *) window + pageoff, other, windowsize - pageoff);

	  offset += windowsize - pageoff;
	  other += windowsize - pageoff;
	  to_copy -= windowsize - pageoff;
	}
      return 0;
    }

  jmp_buf buf;
  void fault (int signo, long int sigcode, struct sigcontext *scp)
    {
      /* This copy has failed whatever sc_error says: report EIO
	 and let the caller retry or fail (see pager-memcpy.c).
	 Bytes copied before the fault are sigcode - window -
	 pageoff; clamp to the window and to what remains so a
	 stray sigcode cannot underflow to_copy.  Signal context:
	 memobj_fault_log, since error() takes malloc/stdio locks
	 the faulting thread may hold.  A fault outside the
	 window (on the OTHER buffer, or in the gap the union
	 preemptor spans) copied nothing this window: fail
	 EIO without touching to_copy.  The !window arm covers
	 a fault before the first vm_map (no window mapped).  */
      if (!window
	  || sigcode < (long int) window
	  || sigcode >= (long int) (window + windowsize))
	{
	  if (scp->sc_error != EKERN_MEMORY_ERROR)
	    memobj_fault_log (sigcode, scp->sc_error);
	  err = EIO;
	  siglongjmp (buf, 1);
	}
      size_t inwindow = sigcode - window;
      size_t copied = inwindow > pageoff ? inwindow - pageoff : 0;

      if (copied > windowsize)
	copied = windowsize;
      if (copied > to_copy)
	copied = to_copy;

      if (scp->sc_error != EKERN_MEMORY_ERROR)
	memobj_fault_log (sigcode, scp->sc_error);
      err = EIO;
      to_copy -= copied;
      siglongjmp (buf, 1);
    }

  if (to_copy == 0)
    /* Short-circuit return if nothing to do.
       ERR would not be initialized by the copy loop in this case.  */
    return 0;

  if (sigsetjmp (buf, 1) == 0)
    {
      sigset_t mask;
      sigemptyset (&mask);
      sigaddset (&mask, SIGSEGV);
      sigaddset (&mask, SIGBUS);
      hurd_catch_signal (mask, window, window + windowsize,
		         &copy, (sighandler_t) &fault);
    }

  if (window)
    munmap ((caddr_t) window, windowsize);

  *size -= to_copy;

  return err;
}

static error_t
memobj_read (struct store *store,
	     store_offset_t addr, size_t index, size_t amount,
	     void **buf, size_t *len)
{
  addr <<= store->log2_block_size;
  if (((size_t) addr & (vm_page_size - 1)) == 0)
    {
      *len = amount;
      *buf = 0;
      /* ADDR is in bytes already (shifted above).  */
      return vm_map (mach_task_self (), (vm_address_t *) buf, amount,
		     0, 1, store->port, addr, 0,
		     VM_PROT_READ, VM_PROT_ALL, VM_INHERIT_NONE);
    }
  else
    {
      error_t err;
      int alloced = 0;
      if (*len < amount)
	{
	  *buf = mmap (0, amount, PROT_READ|PROT_WRITE, MAP_ANON, 0, 0);
	  if (*buf == MAP_FAILED)
	    return errno;
	  alloced = 1;
	}
      *len = amount;
      err = memobj_memcpy (store->port, addr, *buf, len, VM_PROT_READ);
      if (err && alloced)
	munmap (*buf, amount);
      else if (alloced && round_page (*len) < round_page (amount))
	munmap (*buf + round_page (*len),
		round_page (amount) - round_page (*len));
      return err;
    }
}

static error_t
memobj_write (struct store *store,
	      store_offset_t addr, size_t index,
	      const void *buf, size_t len, size_t *amount)
{
  *amount = len;
  /* The fault handler of GNU Mach asks for reading and writing on a
     write fault, so a window to copy into must allow both, as
     libdiskfs does for its copies through a pager.  */
  return memobj_memcpy (store->port, addr << store->log2_block_size,
			(void *) buf, amount, VM_PROT_READ | VM_PROT_WRITE);
}

static error_t
memobj_set_size (struct store *store, size_t newsize)
{
  return EOPNOTSUPP;
}

static error_t
memobj_decode (struct store_enc *enc, const struct store_class *const *classes,
	       struct store **store)
{
  return store_std_leaf_decode (enc, store_memobj_create, store);
}

const struct store_class
store_memobj_class =
{
  .id = STORAGE_MEMORY,
  .name = "memobj",
  .map = memobj_map,
  .read = memobj_read,
  .set_size = memobj_set_size,
  .write = memobj_write,
  .allocate_encoding = store_std_leaf_allocate_encoding,
  .encode = store_std_leaf_encode,
  .decode = memobj_decode,
};
STORE_STD_CLASS (memobj);
