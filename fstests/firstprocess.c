/* Use up all memory with messages while the first process is the largest.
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

/* firstprocess MEGABYTES.  A process fills messages with memory and sends
   them to a port of its own, where nobody receives them, until there is no
   memory left.  What is in a message belongs to no task.  So the kernel, which
   ends the largest task when memory is used up, cannot tell whose it is.

   The process keeps MEGABYTES of memory for itself.  This should be less than
   the first process of the system has, and more than any other task has.  Then
   the kernel has to end this process, which gives all memory back, and not the
   first one, without which nothing is started or restarted any more.  The
   Shepherd as the first process has more than 20 MB:

     firstprocess 14

   Only for a kernel which ends a task when memory is used up, and best without
   paging space.  Exit status 1 if something failed, 2 if the test could not
   begin.  */

#include <errno.h>
#include <error.h>
#include <hurd.h>
#include <hurd/process.h>
#include <mach.h>
#include <mach/message.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/* How much memory goes into one message.  The process has this much more for
   a moment.  */
#define MESSAGE_SIZE (1 << 20)

struct message
{
  mach_msg_header_t head;
  mach_msg_type_long_t type;
  vm_address_t memory;
};

/* The memory which the process keeps.  */
static vm_address_t mine;
static size_t keep;

/* Use that memory all the time.  The kernel cannot look at the map of a task
   which waits for memory with its map locked, and then counts only the pages
   which are mapped.  Those that nobody uses are not mapped for long.  */
static void *
use_mine (void *arg)
{
  size_t i;

  for (;;)
    {
      for (i = 0; i < keep; i += vm_page_size)
	((volatile char *) mine)[i] = 1;
      usleep (1000);
    }
  return arg;
}

/* Send messages with memory until the end.  */
static void
fill_messages (void)
{
  struct message msg;
  mach_port_t port;
  vm_address_t memory;
  pthread_t thread;
  error_t err;
  int i;

  /* Leave a hole behind it.  Otherwise the kernel puts it into one object with
     what goes into the messages, and only a part of that counts as ours.  */
  err = vm_allocate (mach_task_self (), &mine, keep + vm_page_size, TRUE);
  if (err)
    _exit (2);
  memset ((void *) mine, 1, keep);
  vm_deallocate (mach_task_self (), mine + keep, vm_page_size);
  if (pthread_create (&thread, NULL, use_mine, NULL))
    _exit (2);

  for (;;)
    {
      /* A port takes only so many messages.  */
      err = mach_port_allocate (mach_task_self (), MACH_PORT_RIGHT_RECEIVE,
				&port);
      if (! err)
	err = mach_port_set_qlimit (mach_task_self (), port,
				    MACH_PORT_QLIMIT_MAX);
      if (err)
	_exit (3);

      for (i = 0; i < MACH_PORT_QLIMIT_MAX; i++)
	{
	  err = vm_allocate (mach_task_self (), &memory, MESSAGE_SIZE, TRUE);
	  if (err)
	    _exit (4);
	  memset ((void *) memory, 1, MESSAGE_SIZE);

	  memset (&msg, 0, sizeof msg);
	  msg.head.msgh_bits = MACH_MSGH_BITS_COMPLEX
	    | MACH_MSGH_BITS (MACH_MSG_TYPE_MAKE_SEND, 0);
	  msg.head.msgh_size = sizeof msg;
	  msg.head.msgh_remote_port = port;
	  msg.type.msgtl_header.msgt_longform = TRUE;
	  msg.type.msgtl_header.msgt_deallocate = TRUE;
	  msg.type.msgtl_name = MACH_MSG_TYPE_BYTE;
	  msg.type.msgtl_size = 8;
	  msg.type.msgtl_number = MESSAGE_SIZE;
	  msg.memory = memory;
	  err = mach_msg (&msg.head, MACH_SEND_MSG | MACH_SEND_TIMEOUT,
			  sizeof msg, 0, MACH_PORT_NULL, 0, MACH_PORT_NULL);
	  if (err)
	    _exit (5);
	}
    }
}

/* Return whether the first process is still there.  */
static int
first_process_runs (void)
{
  task_t task = MACH_PORT_NULL;
  error_t err = proc_pid2task (getproc (), 1, &task);

  if (err && err != ESRCH && err != EPERM)
    error (2, err, "proc_pid2task");
  /* If it has ended, and nobody has asked for its exit status, the answer is
     no error, but no task either.  */
  return err == EPERM || (! err && task != MACH_PORT_NULL);
}

int
main (int argc, char **argv)
{
  int status;
  pid_t pid;

  if (argc != 2 || atoi (argv[1]) < 1)
    error (2, 0, "usage: firstprocess MEGABYTES");
  keep = (size_t) atoi (argv[1]) << 20;
  if (! first_process_runs ())
    error (2, 0, "there is no first process");

  pid = fork ();
  if (pid < 0)
    error (2, errno, "fork");
  if (pid == 0)
    fill_messages ();

  if (waitpid (pid, &status, 0) < 0)
    error (2, errno, "waitpid");
  if (WIFEXITED (status))
    error (2, 0, "the messages could not be sent, step %d",
	   WEXITSTATUS (status));
  if (WTERMSIG (status) != SIGKILL)
    error (1, 0, "the process ended with signal %d: FAILED", WTERMSIG (status));

  if (! first_process_runs ())
    error (1, 0, "the first process has been ended as well: FAILED");
  puts ("the process which used up the memory was ended, and not the first one");
  return 0;
}
