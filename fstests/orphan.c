/* Children which have ended before their parent are reaped by init.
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

/* orphan [ROUNDS].  A process has a child which ends, does not wait for it
   and ends itself.  The child then belongs to init, which has to reap it.
   Many versions of init do that only when they get SIGCHLD.  For comparison
   the same with a child which ends after its parent.

   A child which nobody has reaped can still be sent a signal.  Exit status 1
   if one was there after the time limit.  */

#include <errno.h>
#include <error.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

#define ROUNDS 5
#define LIMIT 5000		/* Milliseconds.  */
#define STEP 10

/* Return nonzero if the child stayed.  */
static int
one_round (int child_first)
{
  int fds[2], left;
  pid_t parent, child;

  if (pipe (fds) < 0)
    error (2, errno, "pipe");
  parent = fork ();
  if (parent < 0)
    error (2, errno, "fork");
  if (parent == 0)
    {
      child = fork ();
      if (child == 0)
	{
	  usleep (child_first ? 0 : 400000);
	  _exit (0);
	}
      if (write (fds[1], &child, sizeof child) != sizeof child)
	_exit (1);
      usleep (child_first ? 300000 : 0);
      _exit (0);
    }

  if (read (fds[0], &child, sizeof child) != sizeof child || child < 0)
    error (2, errno, "no child");
  close (fds[0]);
  close (fds[1]);
  if (waitpid (parent, NULL, 0) != parent)
    error (2, errno, "waitpid");

  for (left = LIMIT; left > 0 && kill (child, 0) == 0; left -= STEP)
    usleep (STEP * 1000);
  return left <= 0;
}

int
main (int argc, char **argv)
{
  int rounds = argc > 1 ? atoi (argv[1]) : ROUNDS, bad = 0;

  for (int child_first = 1; child_first >= 0; child_first--)
    {
      int stayed = 0;

      for (int i = 0; i < rounds; i++)
	stayed += one_round (child_first);
      printf ("ended %s its parent: %d of %d children stayed\n",
	      child_first ? "before" : "after", stayed, rounds);
      bad |= stayed > 0;
    }
  return bad;
}
