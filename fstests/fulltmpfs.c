/* Copyright (C) 2026 Free Software Foundation, Inc.

   This file is part of the GNU Hurd.

   The GNU Hurd is free software; you can redistribute it and/or
   modify it under the terms of the GNU General Public License as
   published by the Free Software Foundation; either version 2, or (at
   your option) any later version.

   The GNU Hurd is distributed in the hope that it will be useful, but
   WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
   General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with this program; if not, write to the Free Software
   Foundation, 675 Mass Ave, Cambridge, MA 02139, USA.  */

/* fulltmpfs DIRECTORY.  Write to a file in DIRECTORY, a tmpfs which is larger
   than the memory and the paging space together, until there is no room for
   it.  Whoever writes has to get an error then, and the tmpfs has to go on:
   once the file is removed, another one can be made and read.

   With 1 GB of memory and no paging space:

     settrans -ac /mnt /hurd/tmpfs 4G; fulltmpfs /mnt

   Exit status 1 if something failed, 2 if the test could not begin or the
   tmpfs was too small for it.  */

#include <errno.h>
#include <error.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#define PIECE (1 << 20)

static char data[PIECE], back[PIECE];

/* Write to a new file FILE until COUNT pieces are written or it fails.
   Return how many are, and the error in ERR.  */
static size_t
fill (const char *file, size_t count, error_t *err)
{
  ssize_t n;
  size_t i;
  int fd;

  *err = 0;
  fd = open (file, O_WRONLY | O_CREAT | O_EXCL, 0600);
  if (fd < 0)
    {
      *err = errno;
      return 0;
    }
  for (i = 0; i < count; i++)
    {
      n = write (fd, data, PIECE);
      if (n != PIECE)
	{
	  *err = n < 0 ? errno : ENOSPC;
	  break;
	}
    }
  close (fd);
  return i;
}

int
main (int argc, char **argv)
{
  struct stat st;
  struct statvfs fs;
  size_t written, i;
  error_t err;
  int fd;

  if (argc != 2)
    error (2, 0, "usage: fulltmpfs DIRECTORY");
  if (chdir (argv[1]) < 0 || statvfs (".", &fs) < 0)
    error (2, errno, "%s", argv[1]);

  /* If the tmpfs ends, we want to hear about it as an error.  */
  signal (SIGLOST, SIG_IGN);

  for (i = 0; i < PIECE; i++)
    data[i] = i % 251;
  written = fill ("large", fs.f_blocks / (PIECE / fs.f_bsize), &err);
  if (err == 0)
    {
      unlink ("large");
      error (2, 0, "all %zu MB were written, give me a larger tmpfs", written);
    }
  printf ("%zu MB were written, then: %s\n", written, strerror (err));

  if (stat (".", &st) < 0 || statvfs (".", &fs) < 0)
    error (1, errno, "the tmpfs has ended: WRONG");
  if (fs.f_bfree < PIECE / fs.f_bsize)
    {
      unlink ("large");
      error (2, 0, "the tmpfs itself is full, give me a larger one");
    }
  if (unlink ("large") < 0)
    error (1, errno, "remove the file: WRONG");

  if (fill ("small", 1, &err) != 1)
    error (1, err, "write another file: WRONG");
  fd = open ("small", O_RDONLY);
  if (fd < 0 || read (fd, back, PIECE) != PIECE
      || memcmp (data, back, PIECE) != 0)
    error (1, errno, "read another file: WRONG");
  unlink ("small");
  printf ("the tmpfs goes on\n");
  return 0;
}
