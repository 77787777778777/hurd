/* A request of a pager waits for a worker while the pager goes away.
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

/* pagerref [data|return|init|nosenders|lives].  The program is the pager and
   sends the kernel's messages itself.  A second message for the pager waits
   in the queue of the worker which is busy with the first one.  Meanwhile the
   pager is shut down, and another one gets its memory.  */

#include <assert-backtrace.h>
#include <error.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <mach.h>
#include <mach/message.h>
#include <mach/notify.h>
#include <hurd/pager.h>
#include <hurd/ports.h>
#include "memory_object_U.h"

struct user_pager_info { char name; };
static struct user_pager_info ua = { 'A' }, ub = { 'B' }, uf = { 'F' }, us = { 'S' };

static struct port_bucket *bucket;
static struct pager *a, *b;
static pthread_t first_worker;
static volatile int block_first, in_first, let_go, gone_a, gone_b, gone_s, read_b, checked;
static volatile int written_b, seen;
static struct pager *volatile got;
static mach_port_t control_b, name_b;

/* Which pager the message which waited is handed to.  */
kern_return_t __real__pager_S_memory_object_init
  (struct pager *, mach_port_t, mach_port_t, vm_size_t);
kern_return_t __real__pager_S_memory_object_data_request
  (struct pager *, mach_port_t, vm_offset_t, vm_size_t, vm_prot_t);
kern_return_t __real__pager_S_memory_object_data_return
  (struct pager *, mach_port_t, vm_offset_t, pointer_t, vm_size_t,
   boolean_t, boolean_t);

static void
note (struct pager *p)
{
  if (let_go)
    {
      got = p;
      seen++;
    }
}

kern_return_t
__wrap__pager_S_memory_object_init (struct pager *p, mach_port_t control,
				    mach_port_t name, vm_size_t size)
{
  note (p);
  return __real__pager_S_memory_object_init (p, control, name, size);
}

kern_return_t
__wrap__pager_S_memory_object_data_request (struct pager *p,
					    mach_port_t control,
					    vm_offset_t offset,
					    vm_size_t length, vm_prot_t access)
{
  note (p);
  return __real__pager_S_memory_object_data_request (p, control, offset,
						     length, access);
}

kern_return_t
__wrap__pager_S_memory_object_data_return (struct pager *p,
					   mach_port_t control,
					   vm_offset_t offset, pointer_t data,
					   vm_size_t length, boolean_t dirty,
					   boolean_t copy)
{
  note (p);
  return __real__pager_S_memory_object_data_return (p, control, offset, data,
						    length, dirty, copy);
}

error_t
pager_read_page (struct user_pager_info *upi, vm_offset_t page,
		 vm_address_t *buf, int *write_lock)
{
  if (upi == &ub)
    read_b++;
  if (upi == &ua && block_first && ! in_first)
    {
      first_worker = pthread_self ();
      in_first = 1;
      while (! let_go)
	usleep (10000);
    }
  *write_lock = 0;
  return vm_allocate (mach_task_self (), buf, vm_page_size, 1);
}

error_t
pager_write_page (struct user_pager_info *upi, vm_offset_t page,
		  vm_address_t buf)
{
  if (upi == &ub)
    written_b++;
  vm_deallocate (mach_task_self (), buf, vm_page_size);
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
}

error_t
pager_report_extent (struct user_pager_info *upi, vm_address_t *offset,
		     vm_size_t *size)
{
  *offset = 0;
  *size = vm_page_size;
  return 0;
}

static int cleared;

void
pager_clear_user_data (struct user_pager_info *upi)
{
  cleared++;
  if (upi == &us)
    gone_s++;
  if (upi == &ua)
    gone_a++;
  if (upi == &ub)
    gone_b++;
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
  assert_perror_backtrace (err);
  err = mach_port_insert_right (mach_task_self (), p, p,
				MACH_MSG_TYPE_MAKE_SEND);
  assert_perror_backtrace (err);
  return p;
}

/* A send right which libports does not know about.  */
static mach_port_t
send_right (struct pager *p)
{
  mach_port_t port = pager_get_port (p);
  error_t err = mach_port_insert_right (mach_task_self (), port, port,
					MACH_MSG_TYPE_MAKE_SEND);
  assert_perror_backtrace (err);
  return port;
}

static void
no_senders (mach_port_t port, mach_port_mscount_t count)
{
  struct
  {
    mach_msg_header_t head;
    mach_msg_type_t type;
    mach_port_mscount_t count;
  } m;
  static const mach_msg_type_t type =
    { .msgt_name = MACH_MSG_TYPE_INTEGER_32, .msgt_size = 32,
      .msgt_number = 1, .msgt_inline = TRUE };
  error_t err;

  memset (&m, 0, sizeof m);
  m.head.msgh_bits = MACH_MSGH_BITS (MACH_MSG_TYPE_COPY_SEND, 0);
  m.head.msgh_size = sizeof m;
  m.head.msgh_remote_port = port;
  m.head.msgh_id = MACH_NOTIFY_NO_SENDERS;
  m.type = type;
  m.count = count;
  err = mach_msg (&m.head, MACH_SEND_MSG, sizeof m, 0, MACH_PORT_NULL,
		  MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
  assert_perror_backtrace (err);
}

static int
messages (mach_port_t port)
{
  mach_port_status_t s;
  if (mach_port_get_receive_status (mach_task_self (), port, &s))
    return 0;
  return s.mps_msgcount;
}

static struct pager *filler;
static mach_port_t filler_port;

/* The worker calls this at the top of its loop: after the first request and
   before it takes the second one from its queue.  */
int __real_pthread_setcancelstate (int, int *);

int
__wrap_pthread_setcancelstate (int state, int *old)
{
  static int entered;
  int r = __real_pthread_setcancelstate (state, old);

  if (state == PTHREAD_CANCEL_ENABLE && let_go && ! entered
      && pthread_equal (pthread_self (), first_worker))
    {
      int i;

      entered = 1;
      /* A's reference for its send rights is dropped once the receiving
	 threads have been quiescent.  S was destroyed after A, so when S is
	 cleaned that has happened for A too.  */
      for (i = 0; i < 240 && ! gone_s; i++)
	{
	  no_senders (filler_port, 0);
	  usleep (250000);
	}
      assert_backtrace (gone_s);
      /* Take pagers until one lies where A was, if A's memory is free.
	 Those which lie elsewhere are kept.  */
      for (i = 0; i < 40; i++)
	{
	  b = pager_create (&ub, bucket, 0, MEMORY_OBJECT_COPY_DELAY, 0);
	  assert_backtrace (b);
	  if (b == a || ! gone_a)
	    break;
	}
      /* B is a mapped pager like any other: a sender, and a control port of
	 its own.  */
      ports_get_send_right (b);
      control_b = new_port ();
      name_b = new_port ();
      __real__pager_S_memory_object_init (b, control_b, name_b, vm_page_size);
      printf ("A %p, B %p, clean of A has run: %d, tries %d\n",
	      a, b, gone_a, i);
      checked = 1;
    }
  return r;
}

static void
takeover (const char *second)
{
  struct pager_requests *requests;
  mach_port_t port, control = new_port (), name = new_port ();
  error_t err;
  vm_address_t page;
  int ready;

  err = pager_start_workers (bucket, &requests);
  assert_perror_backtrace (err);
  filler = pager_create (&uf, bucket, 0, MEMORY_OBJECT_COPY_DELAY, 0);
  filler_port = send_right (filler);
  a = pager_create (&ua, bucket, 0, MEMORY_OBJECT_COPY_DELAY, 0);
  port = send_right (a);

  memory_object_init (port, control, name, vm_page_size);
  block_first = 1;
  memory_object_data_request (port, control, 0, vm_page_size, VM_PROT_READ);
  while (! in_first)
    usleep (10000);

  if (! strcmp (second, "data"))
    memory_object_data_request (port, control, 0, vm_page_size, VM_PROT_READ);
  else if (! strcmp (second, "return"))
    {
      vm_allocate (mach_task_self (), &page, vm_page_size, 1);
      *(char *) page = 'a';
      memory_object_data_return (port, control, 0, page, vm_page_size, 1, 0);
    }
  else if (! strcmp (second, "init"))
    memory_object_init (port, control, name, vm_page_size);
  else
    no_senders (port, 100);
  while (messages (port))
    usleep (10000);
  usleep (500000);		/* It is in the worker's queue now.  */

  ready = messages (control);	/* init's and the data of nobody yet */
  ports_destroy_right (a);
  ports_port_deref (a);
  struct pager *sentinel = pager_create (&us, bucket, 0,
					 MEMORY_OBJECT_COPY_DELAY, 0);
  send_right (sentinel);
  ports_destroy_right (sentinel);
  ports_port_deref (sentinel);
  let_go = 1;
  while (! checked)
    usleep (10000);
  sleep (2);

  if (! strcmp (second, "nosenders"))
    {
      /* B has a sender, so dropping the creator's reference leaves it.  */
      ports_port_deref (b);
      for (ready = 0; ready < 6 && ! gone_b; ready++)
	{
	  no_senders (filler_port, 0);
	  usleep (300000);
	}
      printf ("second=nosenders: B at A's place %d; clean of B %d; "
	      "clean of A %d\n", a == b, gone_b, gone_a);
      printf ("%s nosenders\n", gone_b || gone_a != 1 ? "FAIL" : "ok");
      exit (gone_b || gone_a != 1);
    }

  /* Messages at the control port: what A has sent before, and one more if
     the second init was answered (memory_object_ready).  */
  int more = messages (control) - ready - 1;
  printf ("second=%s: B at A's place %d; handlers called %d, the message got "
	  "%s; read_page of B %d, write_page of B %d; A's control port got "
	  "%d more; clean of A %d\n",
	  second, a == b, seen, got == NULL ? "no pager" : got == b ? "B" : "A",
	  read_b, written_b, more, gone_a);
  int hit = seen != 1 || got != NULL || gone_a != 1;
  printf ("%s %s\n", hit ? "FAIL" : "ok", second);
  exit (hit);
}

static size_t
vsize (void)
{
  struct task_basic_info info;
  mach_msg_type_number_t n = TASK_BASIC_INFO_COUNT;
  task_info (mach_task_self (), TASK_BASIC_INFO, (task_info_t) &info, &n);
  return info.virtual_size;
}

static void
lives (void)
{
  struct pager_requests *requests;
  size_t start = 0;
  int i, t;
  error_t err = pager_start_workers (bucket, &requests);
  assert_perror_backtrace (err);
  vm_address_t page;
  vm_allocate (mach_task_self (), &page, vm_page_size, 1);

  for (i = 0; i < 1100; i++)
    {
      struct pager *p = pager_create (&uf, bucket, 0,
				      MEMORY_OBJECT_COPY_DELAY, 0);
      mach_port_t port = ports_get_send_right (p), control = new_port (),
		  name = new_port ();
      int before = cleared;

      memory_object_init (port, control, name, vm_page_size);
      memory_object_data_request (port, control, 0, vm_page_size,
				  VM_PROT_READ);
      for (t = 0; messages (control) < 2 && t < 5000; t++)
	usleep (1000);
      memory_object_data_return (port, control, 0, page, vm_page_size, 1, 0);
      memory_object_terminate (port, control, name);
      for (t = 0; messages (port) && t < 5000; t++)
	usleep (1000);
      usleep (1000);
      /* The kernel lets the object go: no senders follows.  */
      mach_port_deallocate (mach_task_self (), port);
      ports_port_deref (p);
      for (t = 0; cleared == before && t < 5000; t++)
	usleep (1000);
      assert_backtrace (cleared == before + 1);
      mach_port_mod_refs (mach_task_self (), control,
			  MACH_PORT_RIGHT_RECEIVE, -1);
      mach_port_mod_refs (mach_task_self (), name,
			  MACH_PORT_RIGHT_RECEIVE, -1);
      if (i == 99)
	start = vsize ();
    }
  long grew = (long) (vsize () - start) / 1024;
  printf ("lives: 1000 after the first 100, cleared %d, memory grew %ld KiB\n",
	  cleared, grew);
  exit (grew > 1024);
}

int
main (int argc, char **argv)
{
  /* One arena and no thread caches: freed memory is there for every
     thread, so the taking over does not depend on who frees.  */
  if (! getenv ("GLIBC_TUNABLES"))
    {
      setenv ("GLIBC_TUNABLES",
	      "glibc.malloc.arena_max=1:glibc.malloc.tcache_count=0", 1);
      execv (argv[0], argv);
      error (1, errno, "execv");
    }
  setvbuf (stdout, NULL, _IOLBF, 0);
  bucket = ports_create_bucket ();
  if (argc > 1 && ! strcmp (argv[1], "lives"))
    lives ();
  takeover (argc > 1 ? argv[1] : "data");
  return 0;
}
