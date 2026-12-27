/* A memory object that ends while libpager calls the kernel for it.
   Copyright (C) 2026 Free Software Foundation, Inc.

   This file is part of the GNU Hurd.

   The GNU Hurd is free software; you can redistribute it and/or modify it
   under the terms of the GNU General Public License as published by the
   Free Software Foundation; either version 2, or (at your option) any
   later version.

   The GNU Hurd is distributed in the hope that it will be useful, but
   WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
   General Public License for more details.

   You should have received a copy of the GNU General Public License along
   with the GNU Hurd; see the file COPYING.  If not, write to the Free
   Software Foundation, 675 Mass Ave, Cambridge, MA 02139, USA.  */

/* The kernel can terminate a memory object at any time, for example because
   the last program has unmapped it.  libpager then gives back its reference
   to the object's control port, and the next port in this task can get the
   same name.  A request that another thread is about to send to the object
   must not go there.

   This program lets the kernel terminate the object just before the request.
   For this it has its own versions of the two kernel calls, which the library
   then uses instead of those of the C library.  Exit status 1 when a case
   failed.  */

#include <errno.h>
#include <error.h>
#include <hurd.h>
#include <hurd/pager.h>
#include <hurd/ports.h>
#include <mach.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static struct port_bucket *bucket;
static vm_address_t mapping;

/* The port the library has called, and what its name stood for when the
   object had ended.  */
static mach_port_t called;
static kern_return_t found;
static mach_port_type_t type;

/* End the memory object with the control port CONTROL.  The message that
   tells the library brings the receive right of this port, which is destroyed
   with the message.  After that the name is a dead name for one who holds a
   reference, and free otherwise.  */
static kern_return_t
end_object (mach_port_t control)
{
  int i;

  called = control;
  vm_deallocate (mach_task_self (), mapping, vm_page_size);
  for (i = 0; i < 1000; i++)
    {
      found = mach_port_type (mach_task_self (), control, &type);
      if (found || (type & MACH_PORT_TYPE_DEAD_NAME))
	break;
      usleep (10000);
    }
  return MACH_SEND_INVALID_DEST;
}

kern_return_t
memory_object_change_attributes (mach_port_t control, boolean_t may_cache,
				 memory_object_copy_strategy_t copy_strategy,
				 mach_port_t reply_to)
{
  return end_object (control);
}

kern_return_t
memory_object_lock_request (mach_port_t control, vm_offset_t offset,
			    vm_size_t size,
			    memory_object_return_t should_return,
			    boolean_t should_flush, vm_prot_t lock_value,
			    mach_port_t reply_to)
{
  return end_object (control);
}

static error_t
change (struct pager *pager)
{
  pager_change_attributes (pager, TRUE, MEMORY_OBJECT_COPY_DELAY, 0);
  return 0;
}

static error_t
change_and_wait (struct pager *pager)
{
  pager_change_attributes (pager, TRUE, MEMORY_OBJECT_COPY_DELAY, 1);
  return 0;
}

static error_t
write_back (struct pager *pager)
{
  return pager_sync (pager, 0);
}

static error_t
write_back_and_wait (struct pager *pager)
{
  return pager_sync (pager, 1);
}

static int
run (const char *what, error_t (*request) (struct pager *))
{
  struct pager *pager;
  const char *wrong = 0;
  mach_port_t port;
  error_t err;

  pager = pager_create (0, bucket, FALSE, MEMORY_OBJECT_COPY_NONE, FALSE);
  if (! pager)
    error (1, errno, "pager_create");
  port = pager_get_port (pager);
  err = mach_port_insert_right (mach_task_self (), port, port,
				MACH_MSG_TYPE_MAKE_SEND);
  if (err)
    error (1, err, "mach_port_insert_right");
  mapping = 0;
  err = vm_map (mach_task_self (), &mapping, vm_page_size, 0, TRUE, port, 0,
		FALSE, VM_PROT_READ | VM_PROT_WRITE,
		VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_NONE);
  if (err)
    error (1, err, "vm_map");
  mach_port_deallocate (mach_task_self (), port);
  *(volatile char *) mapping = 1;

  called = MACH_PORT_NULL;
  err = request (pager);

  if (called == MACH_PORT_NULL)
    wrong = "the kernel was not called";
  else if (found)
    wrong = "the port's name was free before the call";
  else if (! (type & MACH_PORT_TYPE_DEAD_NAME))
    wrong = "the object did not end";
  else if (! mach_port_type (mach_task_self (), called, &type)
	   && (type & MACH_PORT_TYPE_DEAD_NAME))
    wrong = "a reference to the port was not given back";
  else if (err)
    wrong = strerror (err);
  printf ("%s: %s%s\n", what, wrong ? "FAIL: " : "ok", wrong ? wrong : "");
  fflush (stdout);
  ports_port_deref (pager);
  return wrong != 0;
}

int
main (void)
{
  struct pager_requests *workers;
  error_t err;
  int failed = 0;

  alarm (120);
  bucket = ports_create_bucket ();
  if (! bucket)
    error (1, errno, "ports_create_bucket");
  err = pager_start_workers (bucket, &workers);
  if (err)
    error (1, err, "pager_start_workers");

  failed |= run ("change attributes", change);
  failed |= run ("change attributes and wait", change_and_wait);
  failed |= run ("write back", write_back);
  failed |= run ("write back and wait", write_back_and_wait);
  return failed;
}

/* What libpager asks its user for: an object of one page of zeros.  */

error_t
pager_read_page (struct user_pager_info *upi, vm_offset_t page,
		 vm_address_t *buf, int *write_lock)
{
  void *zeros = mmap (0, vm_page_size, PROT_READ | PROT_WRITE,
		      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

  if (zeros == MAP_FAILED)
    return EIO;
  *buf = (vm_address_t) zeros;
  *write_lock = 0;
  return 0;
}

error_t
pager_write_page (struct user_pager_info *upi, vm_offset_t page,
		  vm_address_t buf)
{
  return 0;
}

error_t
pager_unlock_page (struct user_pager_info *upi, vm_offset_t page)
{
  return 0;
}

void
pager_notify_evict (struct user_pager_info *upi, vm_offset_t page)
{
}

error_t
pager_report_extent (struct user_pager_info *upi, vm_address_t *offset,
		     vm_size_t *size)
{
  *offset = 0;
  *size = vm_page_size;
  return 0;
}

void
pager_clear_user_data (struct user_pager_info *upi)
{
}

void
pager_dropweak (struct user_pager_info *upi)
{
}
