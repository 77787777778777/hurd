/* The server of a fifo goes away when the fifo was removed and closed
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

   You should have received a copy of the GNU General Public License
   along with the GNU Hurd; see the file COPYING.  If not, write to the
   Free Software Foundation, 675 Mass Ave, Cambridge, MA 02139, USA.  */

/* fifounlink DIRECTORY.  Make a fifo in DIRECTORY, open it, remove it and
   close it, many times: a shell script does this with "exec 3<>fifo".  Its
   server must go on until the last one has closed the fifo, and then end.

   Then do it the other way round.  The server may be told to go before it
   sees that the fifo was closed, and must end all the same.

   Exit status 1 if servers are left.  */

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

static const char name[] = "fifounlink.tmp";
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

/* Make a fifo and open it.  Return the pid of its server.  */
static pid_t
open_fifo (int *fd)
{
  struct stat st;

  if (mkfifo (name, 0600))
    error (2, errno, "mkfifo");
  *fd = open (name, O_RDWR | O_NONBLOCK);
  if (*fd < 0 || fstat (*fd, &st))
    error (2, errno, "%s", name);
  /* This is answered by the server, with its own pid.  */
  if (! runs (st.st_fsid))
    error (2, 0, "process %d is not the server", (int) st.st_fsid);
  return st.st_fsid;
}

static int
count_left (const char *what, pid_t *pid)
{
  int i, left, tries;

  for (tries = 0; tries < 200; tries++)
    {
      for (left = i = 0; i < ROUNDS; i++)
	left += runs (pid[i]);
      if (! left)
	break;
      usleep (10 * 1000);
    }
  printf ("%s: %d of %d servers are left\n", what, left, ROUNDS);
  return left;
}

int
main (int argc, char **argv)
{
  pid_t pid[ROUNDS];
  int i, fd, fd2, left;
  char c;

  if (argc != 2)
    error (2, 0, "usage: fifounlink DIRECTORY");
  if (chdir (argv[1]))
    error (2, errno, "%s", argv[1]);
  proc = getproc ();

  for (i = 0; i < ROUNDS; i++)
    {
      pid[i] = open_fifo (&fd);
      fd2 = open (name, O_RDWR | O_NONBLOCK);
      if (fd2 < 0 || unlink (name) || close (fd))
	error (2, errno, "%s", name);
      c = 0;
      if (write (fd2, "x", 1) != 1 || read (fd2, &c, 1) != 1 || c != 'x')
	error (2, errno, "a removed fifo does not work any more");
      if (close (fd2))
	error (2, errno, "close");
    }
  left = count_left ("removed, then closed", pid);

  for (i = 0; i < ROUNDS; i++)
    {
      pid[i] = open_fifo (&fd);
      if (close (fd) || unlink (name))
	error (2, errno, "%s", name);
    }
  left += count_left ("closed, then removed", pid);

  return left > 0;
}
