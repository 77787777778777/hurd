/* The end of a task which is just becoming a child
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

   You should have received a copy of the GNU General Public License
   along with the GNU Hurd; see the file COPYING.  If not, write to the Free
   Software Foundation, 675 Mass Ave, Cambridge, MA 02139, USA.  */

/* deadchild [ROUNDS].  A process makes a task its child with proc_child, and
   the task ends at the same time.  The process server may have received the
   request already, but learn first that the task has ended.  Then the child
   is dead before it has a parent.  The parent has to get its status, and the
   server must not release again what the child had: after a few times it
   ends, and the system with it.

   Some threads keep the server busy, so that requests have to wait for each
   other.

   Exit status 1 if a status is wrong.  If none comes, SIGALRM ends the
   program.  */

#include <error.h>
#include <errno.h>
#include <hurd.h>
#include <hurd/process.h>
#include <mach.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define ROUNDS 5000
#define BUSY 3
#define STEPS 50
#define STEP 2000		/* Nanoseconds.  */
#define LIMIT 60		/* Seconds for a hundred rounds.  */

static pthread_barrier_t start, end;
static process_t proc;
static task_t task;
static error_t result;

static void *
make_children (void *arg)
{
  while (1)
    {
      pthread_barrier_wait (&start);
      result = proc_child (proc, task);
      pthread_barrier_wait (&end);
    }
  return NULL;
}

static void *
keep_busy (void *arg)
{
  while (1)
    {
      pid_t space[64], *pids = space;
      mach_msg_type_number_t number = 64;

      if (proc_getallpids (proc, &pids, &number) == 0 && pids != space)
	munmap (pids, number * sizeof *pids);
    }
  return NULL;
}

static void
delay (long int nanoseconds)
{
  struct timespec from, now;

  clock_gettime (CLOCK_MONOTONIC, &from);
  do
    clock_gettime (CLOCK_MONOTONIC, &now);
  while ((now.tv_sec - from.tv_sec) * 1000000000L
	 + now.tv_nsec - from.tv_nsec < nanoseconds);
}

static void
start_thread (void *(*function) (void *))
{
  pthread_t thread;
  int err = pthread_create (&thread, NULL, function, NULL);

  if (err)
    error (2, err, "pthread_create");
}

int
main (int argc, char **argv)
{
  int rounds = argc > 1 ? atoi (argv[1]) : ROUNDS;
  int children = 0, status, i;
  error_t err;
  pid_t pid;

  proc = getproc ();
  pthread_barrier_init (&start, NULL, 2);
  pthread_barrier_init (&end, NULL, 2);
  start_thread (make_children);
  for (i = 0; i < BUSY; i++)
    start_thread (keep_busy);

  for (i = 0; i < rounds; i++)
    {
      if (i % 100 == 0)
	alarm (LIMIT);

      err = task_create (mach_task_self (), 0, &task);
      if (err)
	error (2, err, "task_create");
      err = proc_task2pid (proc, task, &pid);
      if (err)
	error (2, err, "proc_task2pid");

      pthread_barrier_wait (&start);
      delay (i % STEPS * STEP);
      err = task_terminate (task);
      if (err)
	error (2, err, "task_terminate");
      pthread_barrier_wait (&end);
      mach_port_deallocate (mach_task_self (), task);

      /* The server does not find a task which ended before the request.  */
      if (result == ESRCH)
	continue;
      if (result)
	error (2, result, "proc_child");

      children++;
      if (waitpid (pid, &status, 0) != pid)
	error (1, errno, "round %d: waitpid", i + 1);
      if (! WIFSIGNALED (status) || WTERMSIG (status) != SIGKILL)
	error (1, 0, "round %d: a wrong status, %#x", i + 1, status);
    }

  printf ("%d of %d tasks became children and were reaped\n", children,
	  rounds);
  return 0;
}
