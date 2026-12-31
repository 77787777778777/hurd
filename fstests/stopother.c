/* Stopping a task which waits for a page inside the kernel must not stop
   anybody else.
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

/* A child waits inside the kernel for a page of a memory object, once in
   vm_copy and once in mlock.  Its pager is this program, which keeps the
   page back.  The child is sent SIGSTOP.  Some of these waits cannot be
   interrupted, and then the child stops only when the page has come.

   Meanwhile everybody else must be able to go on: fork and execvp, getpgid
   of the child, and waitpid of another one may take LIMIT seconds each.
   Then the child gets its page, has to be reported as stopped, and SIGKILL
   has to end it.

   If the process server does not answer meanwhile, no program starts or
   ends any more in the whole system.  So the pager gives the page after HOLD
   seconds in any case.  Exit status 1 when something took too long or a
   status is wrong, 2 when the test itself could not go on.  */

#include <errno.h>
#include <error.h>
#include <hurd.h>
#include <mach.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* The messages a memory object's pager gets, as in <mach/mach.defs>.  */
#define OBJECT_INIT		2200
#define OBJECT_DATA_REQUEST	2203

#define LIMIT 5
#define HOLD 20

/* The name of the object's port in the child.  */
#define CHILD_OBJECT ((mach_port_t) 0x7000)

static const char *const ways[] = { "vm_copy", "mlock" };

static volatile int asked;	/* the second page was asked for */
static volatile int give;	/* the pager may give it */
static volatile int done;	/* the pager's thread ends */

static double
now (void)
{
  struct timespec t;

  clock_gettime (CLOCK_MONOTONIC, &t);
  return t.tv_sec + t.tv_nsec / 1e9;
}

/* Return the data of the next item of a message, or the address of the data
   if it is not in the message, and step past it.  */
static void *
next_item (char **cursor)
{
  mach_msg_type_long_t *type = (mach_msg_type_long_t *) *cursor;
  boolean_t long_form = type->msgtl_header.msgt_longform;
  char *data = *cursor + (long_form ? sizeof *type : sizeof type->msgtl_header);
  vm_size_t bytes = long_form ? type->msgtl_size * type->msgtl_number
    : type->msgtl_header.msgt_size * type->msgtl_header.msgt_number;

  bytes = type->msgtl_header.msgt_inline ? (bytes + 7) / 8 : sizeof (void *);
  *cursor = data + ((bytes + sizeof (uintptr_t) - 1)
		    & ~(sizeof (uintptr_t) - 1));
  return data;
}

/* Give the kernel a page of zeros for OFFSET.  */
static void
supply (mach_port_t control, vm_offset_t offset)
{
  vm_address_t page;
  error_t err;

  err = vm_allocate (mach_task_self (), &page, vm_page_size, TRUE);
  if (err)
    error (2, err, "vm_allocate");
  err = memory_object_data_supply (control, offset, page, vm_page_size, TRUE,
				   VM_PROT_NONE, FALSE, MACH_PORT_NULL);
  if (err)
    error (2, err, "memory_object_data_supply");
  mach_port_deallocate (mach_task_self (), control);
}

/* Be the pager of the object ARG: give the first page at once, and the second
   one when GIVE is set or HOLD seconds are over.  */
static void *
pager (void *arg)
{
  mach_port_t object = (mach_port_t) (uintptr_t) arg;
  mach_port_t held = MACH_PORT_NULL;
  double since = 0;
  union
  {
    mach_msg_header_t header;
    char space[256];
  } message;

  while (! done)
    {
      mach_msg_return_t mr;
      char *cursor;
      mach_port_t control;

      if (held != MACH_PORT_NULL && (give || now () - since > HOLD))
	{
	  supply (held, vm_page_size);
	  held = MACH_PORT_NULL;
	}

      mr = mach_msg (&message.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0,
		     sizeof message, object, 50, MACH_PORT_NULL);
      if (mr == MACH_RCV_TIMED_OUT)
	continue;
      if (mr != MACH_MSG_SUCCESS)
	error (2, mr, "the pager cannot receive");

      cursor = message.space + sizeof message.header;
      control = *(mach_port_t *) next_item (&cursor);
      if (message.header.msgh_id == OBJECT_INIT)
	{
	  mach_port_t name = *(mach_port_t *) next_item (&cursor);
	  error_t err = memory_object_ready (control, FALSE,
					     MEMORY_OBJECT_COPY_NONE);

	  if (err)
	    error (2, err, "memory_object_ready");
	  mach_port_deallocate (mach_task_self (), control);
	  mach_port_deallocate (mach_task_self (), name);
	}
      else if (message.header.msgh_id == OBJECT_DATA_REQUEST)
	{
	  vm_offset_t offset = *(vm_offset_t *) next_item (&cursor);

	  if (offset == 0)
	    supply (control, offset);
	  else
	    {
	      held = control;
	      since = now ();
	      asked = 1;
	    }
	}
    }
  return NULL;
}

/* The child: when a byte comes through GO, map the object and wait for its
   second page in the kernel.  */
static void __attribute__ ((noreturn))
child (int way, int go)
{
  vm_address_t region = 0;
  error_t err;
  char byte;

  if (read (go, &byte, 1) != 1)
    error (2, errno, "the child cannot read");
  err = vm_map (mach_task_self (), &region, 2 * vm_page_size, 0, TRUE,
		CHILD_OBJECT, 0, FALSE, VM_PROT_READ | VM_PROT_WRITE,
		VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_NONE);
  if (err)
    error (2, err, "vm_map");
  if (way == 0)
    vm_copy (mach_task_self (), region, vm_page_size, region + vm_page_size);
  else
    mlock ((void *) (region + vm_page_size), vm_page_size);

  for (;;)
    pause ();
}

/* Print what the step WHAT took since START; return whether it was too
   long.  */
static int
too_long (const char *what, double start)
{
  double t = now () - start;

  printf ("  %s: %.0f ms%s\n", what, t * 1000, t > LIMIT ? ", TOO LONG" : "");
  return t > LIMIT;
}

/* Wait for CHILD_PID with FLAGS, LIMIT seconds at most.  Return its status, or
   -1.  */
static int
wait_for (pid_t child_pid, int flags)
{
  double start = now ();
  int status;

  while (now () - start < LIMIT)
    {
      pid_t got = waitpid (child_pid, &status, flags | WNOHANG);

      if (got == child_pid)
	return status;
      if (got < 0)
	error (2, errno, "waitpid");
      usleep (10000);
    }
  return -1;
}

static int
one (int way)
{
  int failures = 0, status, go[2];
  pid_t stopped, sender, other;
  mach_port_t object;
  pthread_t thread;
  task_t task;
  double start;
  error_t err;

  asked = give = done = 0;
  err = mach_port_allocate (mach_task_self (), MACH_PORT_RIGHT_RECEIVE,
			    &object);
  if (err)
    error (2, err, "mach_port_allocate");
  err = pthread_create (&thread, NULL, pager, (void *) (uintptr_t) object);
  if (err)
    error (2, err, "pthread_create");
  if (pipe (go) < 0)
    error (2, errno, "pipe");

  stopped = fork ();
  if (stopped < 0)
    error (2, errno, "fork");
  if (stopped == 0)
    child (way, go[0]);
  close (go[0]);
  task = pid2task (stopped);
  if (task == MACH_PORT_NULL)
    error (2, errno, "pid2task");
  err = mach_port_insert_right (task, CHILD_OBJECT, object,
				MACH_MSG_TYPE_MAKE_SEND);
  if (err)
    error (2, err, "mach_port_insert_right");
  mach_port_deallocate (mach_task_self (), task);
  if (write (go[1], "", 1) != 1)
    error (2, errno, "write");
  close (go[1]);

  for (start = now (); ! asked; usleep (10000))
    if (now () - start > LIMIT)
      error (2, 0, "%s does not ask for its page", ways[way]);
  printf ("%s waits for a page, SIGSTOP:\n", ways[way]);

  /* kill returns only when the child has stopped.  */
  sender = fork ();
  if (sender < 0)
    error (2, errno, "fork");
  if (sender == 0)
    _exit (kill (stopped, SIGSTOP) < 0);
  usleep (500000);

  start = now ();
  other = fork ();
  if (other < 0)
    error (2, errno, "fork");
  if (other == 0)
    {
      execlp ("true", "true", NULL);
      _exit (127);
    }
  failures += too_long ("fork", start);

  start = now ();
  if (getpgid (stopped) < 0)
    error (2, errno, "getpgid");
  failures += too_long ("getpgid of the child", start);

  start = now ();
  if (waitpid (other, &status, 0) != other)
    error (2, errno, "waitpid");
  failures += too_long ("execvp and waitpid of another one", start);
  if (status != 0)
    {
      printf ("  the other one: status %#x\n", status);
      failures++;
    }

  give = 1;
  status = wait_for (stopped, WUNTRACED);
  if (status == -1 || ! WIFSTOPPED (status) || WSTOPSIG (status) != SIGSTOP)
    {
      printf ("  the child is not reported as stopped: %#x\n", status);
      failures++;
    }
  status = wait_for (sender, 0);
  if (status != 0)
    {
      printf ("  kill has not returned 0: %#x\n", status);
      failures++;
    }
  kill (stopped, SIGKILL);
  status = wait_for (stopped, 0);
  if (status == -1 || ! WIFSIGNALED (status) || WTERMSIG (status) != SIGKILL)
    {
      printf ("  SIGKILL does not end the child: %#x\n", status);
      failures++;
    }

  done = 1;
  pthread_join (thread, NULL);
  mach_port_mod_refs (mach_task_self (), object, MACH_PORT_RIGHT_RECEIVE, -1);
  return failures;
}

int
main (void)
{
  int failures = 0;
  size_t way;

  setvbuf (stdout, NULL, _IOLBF, 0);
  for (way = 0; way < sizeof ways / sizeof ways[0]; way++)
    failures += one (way);
  printf ("stopother: %s\n", failures ? "failed" : "passed");
  return failures != 0;
}
