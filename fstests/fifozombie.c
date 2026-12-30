/* The process server keeps nothing of a translator which has ended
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

/* fifozombie DIRECTORY.  Make a fifo in DIRECTORY, open it and remove it
   again, many times.  For each one the file system starts a translator,
   which is a child of the file system and ends when the fifo is gone.  The
   process server keeps what it knows of a child until the parent has asked
   for its exit status, so the file system must do that.

   It does so when it starts further ones, and for a few at a time.  So go on
   making fifos until it has asked for all of the first ones.  */

#include <errno.h>
#include <error.h>
#include <fcntl.h>
#include <hurd.h>
#include <hurd/process.h>
#include <mach.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

#define ROUNDS 100
/* Enough of them even if a thousand other translators of this file system
   run.  */
#define MORE 400

static process_t proc;

/* What the process server says about PID: 0 if it does not know it, 1 if it
   has a record of it but the process has ended, 2 if it runs.  */
static int
state (pid_t pid)
{
  task_t task = MACH_PORT_NULL;
  error_t err = proc_pid2task (proc, pid, &task);

  if (err == ESRCH)
    return 0;
  if (err && err != EPERM)
    error (2, err, "proc_pid2task");
  if (! err && task == MACH_PORT_NULL)
    return 1;
  if (! err)
    mach_port_deallocate (mach_task_self (), task);
  return 2;
}

/* Use a fifo and return the pid of its translator.  */
static pid_t
use_fifo (void)
{
  struct stat st;
  int fd, tries;

  if (mkfifo ("fifozombie.tmp", 0600))
    error (2, errno, "mkfifo");
  fd = open ("fifozombie.tmp", O_RDWR | O_NONBLOCK);
  if (fd < 0 || fstat (fd, &st))
    error (2, errno, "fifozombie.tmp");
  /* This is answered by the translator, with its own pid.  */
  if (state (st.st_fsid) != 2)
    error (2, 0, "process %d is not the translator", (int) st.st_fsid);
  if (close (fd) || unlink ("fifozombie.tmp"))
    error (2, errno, "fifozombie.tmp");

  /* When it is told to go it may not know yet that the fifo was closed.
     Then it stays, and is not counted.  */
  for (tries = 0; tries < 20 && state (st.st_fsid) == 2; tries++)
    usleep (10 * 1000);
  return st.st_fsid;
}

int
main (int argc, char **argv)
{
  pid_t pid[ROUNDS];
  int i, more, ended, left;

  if (argc != 2)
    error (2, 0, "usage: fifozombie DIRECTORY");
  if (chdir (argv[1]))
    error (2, errno, "%s", argv[1]);
  proc = getproc ();

  for (i = 0; i < ROUNDS; i++)
    pid[i] = use_fifo ();

  for (more = 0; ; more++)
    {
      ended = left = 0;
      for (i = 0; i < ROUNDS; i++)
	switch (state (pid[i]))
	  {
	  case 1:
	    left++;
	    /* Fall through.  */
	  case 0:
	    ended++;
	  }
      if (! left || more == MORE)
	break;
      use_fifo ();
    }

  printf ("%d of %d translators which have ended are still in the process "
	  "server, after %d more\n", left, ended, more);
  if (ended < ROUNDS / 2)
    error (2, 0, "too few translators have ended");
  return left > 0;
}
