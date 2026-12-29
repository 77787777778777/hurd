/* Removing sockets from a file system.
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

/* socknode [DIRECTORY [COUNT]].  Local sockets get a name in DIRECTORY and
   are removed again.  Their inodes must be free afterwards.

   The test compares numbers which statfs gives for the whole file system,
   so nobody else should make files there at the same time.  It works with
   ext2fs and tmpfs.  */

#include <errno.h>
#include <error.h>
#include <hurd/hurd_types.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/vfs.h>
#include <unistd.h>

/* How long the file system may take to free the last ones, in seconds.  */
#define LIMIT 10

/* The number of inodes in use.  A tmpfs has no fixed number of them: there
   f_files is what is in use.  */
static long
inodes_in_use (const char *directory)
{
  struct statfs st;

  if (statfs (directory, &st) < 0)
    error (2, errno, "statfs %s", directory);
  return st.f_type == FSTYPE_MEMFS ? st.f_files : st.f_files - st.f_ffree;
}

static void
make_and_remove (const char *directory, int number)
{
  struct sockaddr_un name = { .sun_family = AF_LOCAL };
  int fd;

  if (snprintf (name.sun_path, sizeof name.sun_path, "%s/socknode.%d.%d",
		directory, getpid (), number)
      >= sizeof name.sun_path)
    error (2, 0, "the name of the directory is too long");

  fd = socket (AF_LOCAL, SOCK_STREAM, 0);
  if (fd < 0)
    error (2, errno, "socket");
  if (bind (fd, (struct sockaddr *) &name, sizeof name) < 0)
    error (2, errno, "bind %s", name.sun_path);
  if (close (fd) < 0)
    error (2, errno, "close");
  if (unlink (name.sun_path) < 0)
    error (2, errno, "unlink %s", name.sun_path);
}

int
main (int argc, char **argv)
{
  const char *directory = argc > 1 ? argv[1] : ".";
  int count = argc > 2 ? atoi (argv[2]) : 100;
  long before, left;
  int i;

  /* The first one may bring in what stays, such as the server's port.  */
  make_and_remove (directory, 0);
  before = inodes_in_use (directory);

  for (i = 1; i <= count; i++)
    make_and_remove (directory, i);

  for (i = 0; i < LIMIT * 10; i++)
    {
      left = inodes_in_use (directory) - before;
      if (left <= 0)
	break;
      usleep (100000);
    }

  printf ("%d sockets made and removed, %ld of their inodes still in use\n",
	  count, left > 0 ? left : 0);
  return left > 0;
}
