/* Signals for a process which takes none must not fill the process server.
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

/* blockedsig [CHILDREN].  This process stops its own signal thread.  Then many
   children end, one after the other, and each time the process server wants to
   send SIGCHLD.  After a few of them the message queue is full.  The server
   must not keep a thread for every signal which it cannot deliver.  When the
   signal thread runs again, SIGCHLD must arrive.

   Exit status 1 if the server got too many threads, or if no signal came.  */

#include <errno.h>
#include <error.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <hurd.h>
#include <hurd/process.h>
#include <mach.h>
#include <pids.h>

#define CHILDREN 500
#define MORE 50			/* So many new threads are all right.  */
#define LIMIT 10000		/* Milliseconds.  */
#define STEP 10

static volatile sig_atomic_t came;

static void
handler (int signo)
{
  came = 1;
}

/* Return the number of threads of the process server.  */
static int
server_threads (void)
{
  int flags = PI_FETCH_THREADS, nthreads;
  procinfo_t info = NULL;
  data_t waits = NULL;
  mach_msg_type_number_t size = 0, waits_len = 0;
  error_t err;

  err = proc_getprocinfo (getproc (), HURD_PID_PROC, &flags,
			  &info, &size, &waits, &waits_len);
  if (err)
    error (2, err, "proc_getprocinfo");
  nthreads = ((struct procinfo *) info)->nthreads;
  munmap (info, size * sizeof (int));
  if (waits_len)
    munmap (waits, waits_len);
  return nthreads;
}

/* Return the thread which receives our signals: the only other one.  */
static thread_t
signal_thread (void)
{
  thread_t *threads;
  mach_msg_type_number_t n;
  error_t err;

  err = task_threads (mach_task_self (), &threads, &n);
  if (err)
    error (2, err, "task_threads");
  if (n != 2)
    error (2, 0, "%u threads instead of two", n);
  return threads[threads[0] == mach_thread_self ()];
}

int
main (int argc, char **argv)
{
  int children = argc > 1 ? atoi (argv[1]) : CHILDREN;
  thread_t thread = signal_thread ();
  int before, after, left, bad = 0;
  error_t err;

  if (signal (SIGCHLD, handler) == SIG_ERR)
    error (2, errno, "signal");
  before = server_threads ();
  err = thread_suspend (thread);
  if (err)
    error (2, err, "thread_suspend");

  for (int i = 0; i < children; i++)
    {
      pid_t pid = fork ();

      if (pid < 0)
	error (2, errno, "fork");
      if (pid == 0)
	_exit (0);
      if (waitpid (pid, NULL, 0) != pid)
	error (2, errno, "waitpid");
    }

  after = server_threads ();
  printf ("the process server had %d threads, and %d after %d signals\n",
	  before, after, children);
  if (after > before + MORE)
    bad = 1;

  err = thread_resume (thread);
  if (err)
    error (2, err, "thread_resume");
  for (left = LIMIT; left > 0 && !came; left -= STEP)
    usleep (STEP * 1000);
  if (!came)
    {
      printf ("SIGCHLD did not come\n");
      bad = 1;
    }
  return bad;
}
