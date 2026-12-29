/* A pager's page map grows while its eviction is notified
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

/* pagergrow: the program is its own pager and sends the kernel's messages
   itself.  notify_on_evict is set; a page is written back and its eviction
   is notified.  pager_notify_evict runs without the pager's lock: it grows
   the page map itself under the interlock, as a request for a far page does
   (_pager_pagemap_resize moves it with reallocarray), then takes the blocks
   of the old map's size and fills them with a pattern.  The write handler
   must look the entry up again after the notification and must not write
   into the old memory: the pattern is unchanged afterwards.

   The pattern is all ones, because the handler clears the error bits of
   the entry (the only bits it changes) and would be seen to clear them
   here.  */

#include <errno.h>
#include <error.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <mach.h>
#include <mach/message.h>
#include <hurd/pager.h>
#include <hurd/ports.h>
#include "../libpager/priv.h"
#include "memory_object_U.h"

struct user_pager_info { char name; };
static struct user_pager_info upi = { 'A' };

static struct port_bucket *bucket;
static struct pager *pager;
static mach_port_t port, control, name;

/* The page the map grows to.  _pager_pagemap_resize divides its offset by
   the page size: GROW_PAGES pages makes the map GROW_PAGES entries (200
   bytes) where it had one entry (two bytes).  */
#define GROW_PAGES 100

/* The memory which took the place of the old map: all the blocks of the
   old map's size, each filled with a pattern.  */
#define NBLOCKS 512
static unsigned char *blocks[NBLOCKS];
static size_t block_size;
static unsigned char *guard;

static volatile int notified;
static volatile int written;
static volatile int engaged;

error_t
pager_read_page (struct user_pager_info *upi, vm_offset_t page,
		 vm_address_t *buf, int *write_lock)
{
  *write_lock = 0;
  return vm_allocate (mach_task_self (), buf, vm_page_size, 1);
}

error_t
pager_write_page (struct user_pager_info *upi, vm_offset_t page,
		  vm_address_t buf)
{
  __atomic_add_fetch (&written, 1, __ATOMIC_SEQ_CST);
  return 0;
}

error_t
pager_unlock_page (struct user_pager_info *upi, vm_offset_t address)
{
  return 0;
}

void
pager_notify_evict (struct user_pager_info *upi, vm_offset_t page)
{
  size_t i;
  short *before;
  error_t err;

  if (__atomic_exchange_n (&notified, 1, __ATOMIC_SEQ_CST))
    return;

  /* Let the map grow behind the write handler, as another request does
     while the interlock is dropped: the resize moves the array
     (reallocarray) and frees the old memory (one entry, two bytes).
     pager_notify_evict runs without the pager's lock.  */
  pthread_mutex_lock (&pager->interlock);
  before = pager->pagemap;
  err = _pager_pagemap_resize (pager, (vm_address_t) GROW_PAGES
				      * vm_page_size);
  if (err || before == pager->pagemap)
    {
      pthread_mutex_unlock (&pager->interlock);
      printf ("the map did not move: nothing was tested\n");
      exit (77);
    }
  pthread_mutex_unlock (&pager->interlock);

  /* Take the blocks of the old map's size and keep them, marked.  */
  block_size = sizeof (short);
  for (i = 0; i < NBLOCKS; i++)
    {
      blocks[i] = malloc (block_size);
      if (! blocks[i])
	error (1, 0, "malloc");
      memset (blocks[i], 0xff, block_size);
    }

  __atomic_store_n (&engaged, 1, __ATOMIC_SEQ_CST);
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

static mach_port_t
new_port (void)
{
  mach_port_t p;
  error_t err = mach_port_allocate (mach_task_self (),
				    MACH_PORT_RIGHT_RECEIVE, &p);
  if (err)
    error (1, err, "mach_port_allocate");
  err = mach_port_insert_right (mach_task_self (), p, p,
				MACH_MSG_TYPE_MAKE_SEND);
  if (err)
    error (1, err, "mach_port_insert_right");
  return p;
}

static int
messages (mach_port_t port)
{
  mach_port_status_t s;
  if (mach_port_get_receive_status (mach_task_self (), port, &s))
    return 0;
  return s.mps_msgcount;
}

#define TUNABLES "glibc.malloc.arena_max=1:glibc.malloc.tcache_count=0"

int
main (int argc, char **argv)
{
  struct pager_requests *requests;
  vm_address_t page;
  error_t err;
  size_t i, j;
  int changed;

  /* One arena and no thread caches: freed memory is there for every
     thread, so the taking over does not depend on who frees.  */
  if (! getenv ("PAGERGROW_TUNABLES_SET"))
    {
      const char *old = getenv ("GLIBC_TUNABLES");
      char *tunables;
      if (old && *old)
	{
	  if (asprintf (&tunables, "%s:%s", old, TUNABLES) < 0)
	    error (1, 0, "asprintf");
	}
      else
	tunables = strdup (TUNABLES);
      if (! tunables)
	error (1, 0, "strdup");
      if (setenv ("GLIBC_TUNABLES", tunables, 1)
	  || setenv ("PAGERGROW_TUNABLES_SET", "1", 1))
	error (1, errno, "setenv");
      execvp (argv[0], argv);
      error (1, errno, "execvp");
    }
  setvbuf (stdout, NULL, _IOLBF, 0);

  bucket = ports_create_bucket ();
  err = pager_start_workers (bucket, &requests);
  if (err)
    error (1, err, "pager_start_workers");
  pager = pager_create (&upi, bucket, 0, MEMORY_OBJECT_COPY_DELAY, 1);
  if (! pager)
    error (1, 0, "pager_create");
  port = pager_get_port (pager);
  err = mach_port_insert_right (mach_task_self (), port, port,
				MACH_MSG_TYPE_MAKE_SEND);
  if (err)
    error (1, err, "mach_port_insert_right");
  control = new_port ();
  name = new_port ();
  memory_object_init (port, control, name, vm_page_size);

  /* The init is answered when memory_object_ready arrives.  */
  for (i = 0; i < 5000 && ! messages (control); i++)
    usleep (1000);
  if (! messages (control))
    error (1, 0, "no ready");

  /* One entry for the map, and a block right after it: when the map
     grows later, reallocarray cannot extend it in place and moves it.  */
  pthread_mutex_lock (&pager->interlock);
  err = _pager_pagemap_resize (pager, vm_page_size);
  pthread_mutex_unlock (&pager->interlock);
  if (err)
    error (1, err, "_pager_pagemap_resize");
  guard = malloc (sizeof (short));
  if (! guard)
    error (1, 0, "malloc");
  memset (guard, 0x5a, sizeof (short));

  /* The write of the page: its eviction is notified; the map grows and
     the old memory is patterned.  Then the handler writes its entry.  */
  err = vm_allocate (mach_task_self (), &page, vm_page_size, 1);
  if (err)
    error (1, err, "vm_allocate");
  memset ((void *) page, 'A', vm_page_size);
  memory_object_data_return (port, control, 0, page, vm_page_size, 1, 0);

  for (i = 0; i < 5000 && ! __atomic_load_n (&engaged, __ATOMIC_SEQ_CST); i++)
    usleep (1000);
  if (! __atomic_load_n (&engaged, __ATOMIC_SEQ_CST))
    {
      printf ("no notification: written %d notified %d\n", written, notified);
      return 1;
    }
  /* The handler finishes right after the notification: it locks the
     interlock, writes the entry and lets termination.  */
  usleep (300000);

  changed = 0;
  for (i = 0; i < NBLOCKS; i++)
    for (j = 0; j < block_size; j++)
      if (blocks[i][j] != 0xff)
	changed++;

  printf ("pattern: %d blocks of %zu bytes, %d changed\n",
	  NBLOCKS, block_size, changed);
  printf ("%s\n", changed ? "FAIL" : "ok");
  return changed != 0;
}
