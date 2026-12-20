/* Map the disk image and handle faults accessing it.
   Copyright (C) 1996,97,99,2001,02 Free Software Foundation, Inc.
   Written by Roland McGrath.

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

#include <assert-backtrace.h>
#include <error.h>
#include <errno.h>
#include <stddef.h>
#include <unistd.h>

#include "diskfs.h"
#include <hurd/ports.h>
#include <hurd/sigpreempt.h>
#include <mach.h>
#include "diskfs-pager.h"

/* Exit status for a disk-image fault with no recoverable jump buffer
   (see fault_handler).  128 + signal mirrors the shell convention for
   death by signal, so a translator dying this way is distinguishable
   from an ordinary error exit in logs. */
#define DISK_FAULT_EXIT_BASE 128

__thread struct disk_image_user *diskfs_exception_diu;

struct pager *diskfs_disk_pager;
struct pager_requests *diskfs_disk_pager_requests;

static void fault_handler (int sig, long int sigcode, struct sigcontext *scp);
static struct hurd_signal_preemptor preemptor =
  {
  .preemptor = NULL,
  .handler = (sighandler_t) &fault_handler,
  };

void
diskfs_start_disk_pager (struct user_pager_info *upi,
			 struct port_bucket *pager_bucket,
			 int may_cache, int notify_on_evict,
			 size_t size, void **image)
{
  error_t err;
  mach_port_t disk_pager_port;

  /* Start libpagers worker threads.  */
  err = pager_start_workers (pager_bucket, &diskfs_disk_pager_requests);
  if (err)
    error (2, err, "creating pager worker threads failed");

  /* Create the pager.  */
  diskfs_disk_pager = pager_create (upi, pager_bucket,
				    may_cache, MEMORY_OBJECT_COPY_NONE,
				    notify_on_evict);
  if (diskfs_disk_pager == NULL)
    error (2, errno, "creating diskfs_disk_pager failed");

  /* Get a port to the disk pager.  */
  disk_pager_port = pager_get_port (diskfs_disk_pager);
  err = mach_port_insert_right (mach_task_self (), disk_pager_port,
				disk_pager_port, MACH_MSG_TYPE_MAKE_SEND);
  if (err)
    error (2, err, "mach_port_insert_right");

  /* Now map the disk image.  */
  *image = 0;
  err = vm_map (mach_task_self (), (vm_address_t *)image, size,
		0, 1, disk_pager_port, 0, 0,
		VM_PROT_READ | (diskfs_readonly ? 0 : VM_PROT_WRITE),
		VM_PROT_READ | VM_PROT_WRITE,
		VM_INHERIT_NONE);
  if (err)
    error (2, err, "cannot vm_map whole disk");

  /* Set up the signal preemptor to catch faults on the disk image.  */
  preemptor.first = (vm_address_t) *image;
  preemptor.last = ((vm_address_t) *image + size);
  sigemptyset (&preemptor.signals);
  sigaddset (&preemptor.signals, SIGSEGV);
  sigaddset (&preemptor.signals, SIGBUS);
  hurd_preempt_signals (&preemptor);

  /* We have the mapping; we no longer need the send right.  */
  mach_port_deallocate (mach_task_self (), disk_pager_port);
}

/* Return the pager object offset of the page containing ADDR, which must be
   an address inside the disk image mapping.  The pager records errors per
   object offset, not per faulting address, and the disk image is mapped at
   a non-zero base address, so the offset has to be computed explicitly.
   libpager/pager-memcpy.c performs the same conversion for the mappings it
   installs itself.  */
static vm_address_t
disk_image_offset (vm_address_t addr)
{
  return addr - preemptor.first;
}

static void
fault_handler (int sig, long int sigcode, struct sigcontext *scp)
{
  sigjmp_buf *env;
  error_t err;
  vm_address_t offset;

  /* SIGCODE is the faulting address; it lies within the disk image mapping
     because the signal preemptor only fires for those addresses.  */
  offset = disk_image_offset ((vm_address_t) sigcode);

  if (diskfs_exception_diu == NULL)
    /* A fault outside any diskfs_catch_exception region has no
       jump buffer to recover to.  Log and exit: silently
       corrupting state is worse, and _exit needs no signal
       delivery (the faulting signal is blocked in the handler,
       so a re-raise would never arrive).  Fatal in every build. */
    {
      pager_fault_log ("disk image (no catch)", sigcode, scp->sc_error, 1);
      _exit (DISK_FAULT_EXIT_BASE + sig);
    }

  env = &diskfs_exception_diu->env;

  /* Clear the record, since the faulting thread will not.  */
  diskfs_exception_diu = diskfs_exception_diu->next;

  /* Fetch the error code from the pager (peek: trylock, no growth;
     see pager_peek_error).  Any fault with no recorded page error
     -- a different sc_error, or a cleared/never-recorded page --
     reports EIO below, so one bad page fails one operation.
     Logging here is signal-context: pager_fault_log only, since
     error() takes malloc/stdio locks the faulting thread may hold. */
  err = pager_peek_error (diskfs_disk_pager, offset);
  if (err == 0)
    {
      /* No recorded error for this page (cleared by a concurrent
	 page-in, never recorded, or a non-EKERN_MEMORY_ERROR code).
	 The access failed, so report EIO: one bad page fails one
	 operation and the filesystem stays alive. */
      pager_fault_log ("disk image (no pager error)", offset, scp->sc_error, 0);
      err = EIO;
    }

  /* Make `diskfs_catch_exception' return the error code, restoring
     the signal mask saved by sigsetjmp.  */
  siglongjmp (*env, err);
}
