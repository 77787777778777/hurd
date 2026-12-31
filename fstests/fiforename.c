/* The server of a fifo ends when a rename took its last name away
   Copyright (C) 2026 Free Software Foundation, Inc.

   This file is part of the GNU Hurd.

   The GNU Hurd is free software; you can redistribute it and/or modify
   it under the terms of the GNU General Public License as published by
   the Free Software Foundation; either version 2, or (at your option)
   any later version.

   The GNU Hurd is distributed in the hope that it will be useful, but
   WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
   General Public License for more details.

   You should have received a copy of the GNU General Public License along
   with the GNU Hurd; see the file COPYING.  If not, write to the Free
   Software Foundation, 675 Mass Ave, Cambridge, MA 02139, USA.  */

/* fiforename DIRECTORY.  Make a fifo in DIRECTORY, open and close it, and
   rename another file over it: "mkfifo a; : <>a; mv -f b a".  Nobody can use
   the fifo any more, so its server must end, as it does after "rm a".

   Exit status 1 if servers are left, 2 if the test cannot be made.  */

#include <errno.h>
#include <error.h>
#include <fcntl.h>
#include <hurd.h>
#include <hurd/process.h>
#include <mach.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

#define ROUNDS 50

static const char fifo[] = "fiforename.fifo";
static const char other[] = "fiforename.other";
static process_t proc;

static int
runs (pid_t pid)
{
  task_t task = MACH_PORT_NULL;
  error_t err = proc_pid2task (proc, pid, &task);

  if (err == ESRCH)
    return 0;
  if (err && err != EPERM)
    error (2, err, "proc_pid2task");
  if (! err && task == MACH_PORT_NULL)
    /* It has ended, but its parent has not asked for the exit status.  */
    return 0;
  if (! err)
    mach_port_deallocate (mach_task_self (), task);
  return 1;
}

int
main (int argc, char **argv)
{
  pid_t pid[ROUNDS];
  int i, fd, left, tries;
  struct stat st;

  if (argc != 2)
    error (2, 0, "usage: fiforename DIRECTORY");
  if (chdir (argv[1]))
    error (2, errno, "%s", argv[1]);
  proc = getproc ();

  for (i = 0; i < ROUNDS; i++)
    {
      unlink (fifo);
      if (mkfifo (fifo, 0600))
	error (2, errno, "mkfifo");
      fd = open (fifo, O_RDWR | O_NONBLOCK);
      if (fd < 0 || fstat (fd, &st) || close (fd))
	error (2, errno, "%s", fifo);

      /* The server has answered this, with its own pid.  */
      pid[i] = st.st_fsid;
      if (! runs (pid[i]))
	error (2, 0, "process %d is not the server", (int) pid[i]);

      fd = open (other, O_CREAT | O_WRONLY, 0600);
      if (fd < 0 || close (fd) || rename (other, fifo))
	error (2, errno, "rename %s to %s", other, fifo);
    }

  for (tries = 0; tries < 200; tries++)
    {
      for (left = i = 0; i < ROUNDS; i++)
	left += runs (pid[i]);
      if (! left)
	break;
      usleep (10 * 1000);
    }

  unlink (fifo);
  printf ("%d of %d servers are left\n", left, ROUNDS);
  return left > 0;
}
