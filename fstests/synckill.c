/* A program which is killed while it syncs a file does no harm to others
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

/* synckill DIRECTORY [ROUNDS].  A child writes a file in DIRECTORY and syncs
   it, again and again, until it is killed.  After that this process must still
   be able to write a file and to sync it.

   A file system with a journal writes the journal in the call of the child.
   That can be interrupted if the file system is in a file, so run it on one:

     mke2fs -j FILE; settrans -ac DIRECTORY /hurd/ext2fs $PWD/FILE

   Exit status 1 if this process cannot write any more, 2 if the test cannot
   be made.  It ends with SIGALRM if the file system does not answer for a
   minute.  */

#include <errno.h>
#include <error.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

/* Write a small file and sync it.  Return the error.  */
static int
write_file (const char *name)
{
  int fd = open (name, O_CREAT | O_TRUNC | O_WRONLY, 0600);
  int err = 0;

  if (fd < 0)
    return errno;
  if (write (fd, "x", 1) != 1 || fsync (fd))
    err = errno;
  if (close (fd) && ! err)
    err = errno;
  return err;
}

int
main (int argc, char **argv)
{
  int rounds = argc > 2 ? atoi (argv[2]) : 300;
  int i, err, status;
  pid_t pid;

  if (argc < 2 || argc > 3 || rounds < 1)
    error (2, 0, "usage: synckill DIRECTORY [ROUNDS]");
  if (chdir (argv[1]))
    error (2, errno, "%s", argv[1]);
  err = write_file ("synckill.ours");
  if (err)
    error (2, err, "cannot write a file at the start");

  for (i = 0; i < rounds; i++)
    {
      pid = fork ();
      if (pid < 0)
	error (2, errno, "fork");
      if (pid == 0)
	for (;;)
	  write_file ("synckill.child");

      usleep (5000 + random () % 20000);
      kill (pid, SIGKILL);
      if (waitpid (pid, &status, 0) != pid)
	error (2, errno, "waitpid");

      alarm (60);
      err = write_file ("synckill.ours");
      alarm (0);
      if (err)
	error (1, err, "after %d of %d rounds nothing can be written",
	       i + 1, rounds);
    }

  unlink ("synckill.child");
  unlink ("synckill.ours");
  printf ("%d processes were killed, and all goes on\n", rounds);
  return 0;
}
