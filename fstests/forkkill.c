/* SIGKILL for a process while it forks: no child may stay behind.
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

/* forkkill [ROUNDS].  A process forks again and again, and each of its
   children exits at once.  SIGKILL ends it at any point of this.  A child
   which was not complete yet can neither run nor be waited for.  If it stays,
   it keeps the ports it has got: here the writing end of a pipe, which then
   never ends for its reader.

   Then a process creates a task and ends without having made it a child.
   init has to reap the task, whether it ends first, at the same time, or not
   at all by itself.

   Exit status 1 if a child stayed.  */

#include <error.h>
#include <errno.h>
#include <hurd.h>
#include <mach.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define ROUNDS 100
#define LIMIT 5000		/* Milliseconds.  */
#define STEP 10
#define TASKS 3

static void __attribute__ ((noreturn))
fork_for_ever (void)
{
  while (1)
    {
      pid_t pid = fork ();

      if (pid == 0)
	_exit (0);
      if (pid > 0)
	waitpid (pid, NULL, 0);
    }
}

static const char *const when[] =
  { "before its creator", "together with it", "not by itself" };
enum { BEFORE, TOGETHER, NOT };

/* Return nonzero if a task which was never made a child stays.  */
static int
one_task (int ends)
{
  int fds[2], left;
  pid_t creator, pid;

  if (pipe (fds) < 0)
    error (2, errno, "pipe");
  creator = fork ();
  if (creator < 0)
    error (2, errno, "fork");
  if (creator == 0)
    {
      task_t task;

      if (task_create (mach_task_self (), 0, &task))
	_exit (1);
      pid = task2pid (task);
      if (write (fds[1], &pid, sizeof pid) != sizeof pid)
	_exit (1);
      if (ends != NOT)
	task_terminate (task);
      if (ends == BEFORE)
	usleep (100000);
      _exit (0);
    }

  close (fds[1]);
  if (read (fds[0], &pid, sizeof pid) != sizeof pid || pid <= 0)
    error (2, errno, "no task");
  close (fds[0]);
  if (waitpid (creator, NULL, 0) != creator)
    error (2, errno, "waitpid");

  /* A process which nobody has reaped can still be sent a signal.  */
  for (left = LIMIT;
       left > 0 && (kill (pid, 0) == 0 || errno == EPERM); left -= STEP)
    usleep (STEP * 1000);
  return left <= 0;
}

int
main (int argc, char **argv)
{
  int rounds = argc > 1 ? atoi (argv[1]) : ROUNDS, stayed = 0;

  for (int i = 0; i < rounds; i++)
    {
      struct timespec delay = { 0, 2000000 + i * 7919 % 3000 * 1000 };
      struct pollfd reader;
      int fds[2], ready;
      pid_t pid;

      if (pipe (fds) < 0)
	error (2, errno, "pipe");
      pid = fork ();
      if (pid < 0)
	error (2, errno, "fork");
      if (pid == 0)
	{
	  close (fds[0]);
	  fork_for_ever ();
	}
      close (fds[1]);
      nanosleep (&delay, NULL);
      if (kill (pid, SIGKILL) < 0)
	error (2, errno, "kill");
      if (waitpid (pid, NULL, 0) != pid)
	error (2, errno, "waitpid");

      reader.fd = fds[0];
      reader.events = POLLIN;
      ready = poll (&reader, 1, LIMIT);
      if (ready < 0)
	error (2, errno, "poll");
      if (ready == 0)
	stayed++;
      close (fds[0]);
    }

  printf ("%d of %d processes left a child behind\n", stayed, rounds);

  for (int ends = BEFORE; ends <= NOT; ends++)
    {
      int bad = 0;

      for (int i = 0; i < TASKS; i++)
	bad += one_task (ends);
      printf ("task ended %s: %d of %d stayed\n", when[ends], bad, TASKS);
      stayed += bad;
    }
  return stayed > 0;
}
