/* Test that proc keeps its references to tasks when a new task cannot join
   the task namespace of its creator.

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

/* Run it as root.  Each case runs in a process of its own, because a
   process cannot leave its task namespace.  The process which looks at the
   results does not wait for it: with the first fault proc loses track of
   it.  */

#include <error.h>
#include <hurd.h>
#include <hurd/process.h>
#include <mach.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PROC_PID 4
#define TASKS 60
/* proc cannot get one more reference to a right than this.  */
#define UREFS_TOP 65534

static task_t proctask;

/* Return the number of names of type TYPE which proc has, and if FOUND, the
   name of the send right to PORT.  */
static int
names (mach_port_type_t type, mach_port_t port, mach_port_t *found)
{
  mach_port_t *n = NULL;
  mach_port_type_t *t = NULL;
  mach_msg_type_number_t nn = 0, nt = 0, i;
  int count = 0;
  error_t err = mach_port_names (proctask, &n, &nn, &t, &nt);
  if (err)
    error (2, err, "mach_port_names");
  if (found)
    *found = MACH_PORT_NULL;

  for (i = 0; i < nn; i++)
    {
      mach_port_t right;
      mach_msg_type_name_t poly;

      if (! (t[i] & type))
	continue;
      count++;
      if (! found || *found != MACH_PORT_NULL
	  || mach_port_extract_right (proctask, n[i], MACH_MSG_TYPE_COPY_SEND,
				      &right, &poly))
	continue;
      /* A task has one name for all its rights to a port.  */
      if (right == port)
	*found = n[i];
      if (MACH_PORT_VALID (right))
	mach_port_deallocate (mach_task_self (), right);
    }

  vm_deallocate (mach_task_self (), (vm_address_t) n, nn * sizeof *n);
  vm_deallocate (mach_task_self (), (vm_address_t) t, nt * sizeof *t);
  return count;
}

/* Make a task namespace for this process.  */
static mach_port_t
make_namespace (void)
{
  mach_port_t port;
  error_t err = mach_port_allocate (mach_task_self (),
				    MACH_PORT_RIGHT_RECEIVE, &port);
  if (! err)
    err = proc_make_task_namespace (getproc (), port, MACH_MSG_TYPE_MAKE_SEND);
  if (err)
    error (2, err, "proc_make_task_namespace");
  return port;
}

/* Make N tasks, let proc hear of them, and end them.  */
static void
create_tasks (int n)
{
  task_t tasks[TASKS];
  int i;

  for (i = 0; i < n; i++)
    {
      error_t err = task_create (mach_task_self (), 0, &tasks[i]);
      if (err)
	error (2, err, "task_create");
    }
  sleep (1);
  for (i = 0; i < n; i++)
    {
      task_terminate (tasks[i]);
      mach_port_deallocate (mach_task_self (), tasks[i]);
    }
  sleep (1);
}

/* The reference to the namespace which the new task needs cannot be had.  */
static int
creator_stays_known (void)
{
  mach_port_t port = make_namespace (), name;
  mach_port_urefs_t refs;
  task_t task = MACH_PORT_NULL;
  error_t err;

  names (MACH_PORT_TYPE_SEND, port, &name);
  if (name == MACH_PORT_NULL)
    error (2, 0, "proc has no right to the namespace");
  err = mach_port_get_refs (proctask, name, MACH_PORT_RIGHT_SEND, &refs);
  if (! err)
    err = mach_port_mod_refs (proctask, name, MACH_PORT_RIGHT_SEND,
			      UREFS_TOP - refs);
  if (err)
    error (2, err, "mach_port_mod_refs");

  create_tasks (1);

  err = proc_pid2task (getproc (), getpid (), &task);
  if (err)
    printf ("# proc_pid2task: %s\n", strerror (err));
  else if (task != mach_task_self ())
    printf ("# proc_pid2task returns another port than our task\n");
  return ! err && task == mach_task_self ();
}

/* Nobody listens to the namespace any more.  */
static int
no_dead_names (void)
{
  mach_port_t port = make_namespace ();
  int before, after;

  mach_port_mod_refs (mach_task_self (), port, MACH_PORT_RIGHT_RECEIVE, -1);
  sleep (1);
  before = names (MACH_PORT_TYPE_DEAD_NAME, MACH_PORT_NULL, NULL);
  create_tasks (TASKS);
  after = names (MACH_PORT_TYPE_DEAD_NAME, MACH_PORT_NULL, NULL);
  printf ("# %d tasks: proc had %d dead names, now %d\n", TASKS, before, after);
  /* Other processes come and go too.  */
  return after - before < TASKS / 2;
}

static int
run (int (*test) (void))
{
  int fds[2], ok = 0;
  struct pollfd p;

  if (pipe (fds))
    error (2, errno, "pipe");
  switch (fork ())
    {
    case -1:
      error (2, errno, "fork");
    case 0:
      ok = test ();
      fflush (NULL);
      write (fds[1], &ok, sizeof ok);
      _exit (0);
    }
  close (fds[1]);
  p.fd = fds[0];
  p.events = POLLIN;
  if (poll (&p, 1, 30000) != 1 || read (fds[0], &ok, sizeof ok) != sizeof ok)
    {
      printf ("# no answer\n");
      ok = 0;
    }
  close (fds[0]);
  return ok;
}

int
main (void)
{
  int one, two;
  error_t err = proc_pid2task (getproc (), PROC_PID, &proctask);
  if (err)
    error (77, err, "cannot get proc's task, run this as root");

  setvbuf (stdout, NULL, _IOLBF, 0);
  puts ("1..2");
  one = run (creator_stays_known);
  printf ("%sok 1 - proc still knows a process whose new task cannot join its"
	  " namespace\n", one ? "" : "not ");
  two = run (no_dead_names);
  printf ("%sok 2 - proc keeps no names of tasks made in a dead namespace\n",
	  two ? "" : "not ");
  return ! (one && two);
}
