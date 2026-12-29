/* Ask a file system for the storage of a file which is empty, and again
   when it has blocks.

   Copyright (C) 2026 Free Software Foundation, Inc.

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
   Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.  */

/* storage DIRECTORY.  The server of DIRECTORY must still be there
   afterwards.  Any user can ask for this, as with storeinfo.  */

#include <errno.h>
#include <error.h>
#include <fcntl.h>
#include <hurd.h>
#include <hurd/fs.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define ROUNDS 100

static error_t
ask (int fd)
{
  mach_port_t port_buf[4], *ports = port_buf;
  int int_buf[16], *ints = int_buf;
  off_t offset_buf[4], *offsets = offset_buf;
  char data_buf[64], *data = data_buf;
  mach_msg_type_number_t nports = 4, nints = 16, noffsets = 4, ndata = 64, i;
  file_t file = getdport (fd);
  error_t err;

  if (file == MACH_PORT_NULL)
    return errno;
  err = file_get_storage_info (file, &ports, &nports, &ints, &nints,
			       &offsets, &noffsets, &data, &ndata);
  mach_port_deallocate (mach_task_self (), file);
  if (err)
    return err;
  for (i = 0; i < nports; i++)
    if (MACH_PORT_VALID (ports[i]))
      mach_port_deallocate (mach_task_self (), ports[i]);
  if (ports != port_buf)
    munmap (ports, nports * sizeof *ports);
  if (ints != int_buf)
    munmap (ints, nints * sizeof *ints);
  if (offsets != offset_buf)
    munmap (offsets, noffsets * sizeof *offsets);
  if (data != data_buf)
    munmap (data, ndata);
  return 0;
}

int
main (int argc, char **argv)
{
  static const char *const what[] = { "an empty file", "a file with blocks" };
  static char buf[64 * 1024];
  struct stat st;
  int fd, i, j;

  if (argc != 2)
    error (2, 0, "usage: storage DIRECTORY");
  if (chdir (argv[1]) < 0)
    error (2, errno, "%s", argv[1]);
  setvbuf (stdout, NULL, _IOLBF, 0);
  fd = open ("storage", O_RDWR | O_CREAT | O_TRUNC, 0600);
  if (fd < 0)
    error (2, errno, "storage");

  for (i = 0; i < 2; i++)
    {
      for (j = 0; j < ROUNDS; j++)
	{
	  error_t err = ask (fd);

	  if (! err && stat (".", &st) < 0)
	    err = errno;
	  if (err)
	    {
	      printf ("the storage of %s: %s: WRONG\n", what[i],
		      strerror (err));
	      return 1;
	    }
	}
      printf ("the storage of %s: right\n", what[i]);
      if (i == 0 && write (fd, buf, sizeof buf) != sizeof buf)
	error (2, errno, "write");
    }

  if (unlink ("storage") < 0)
    error (2, errno, "unlink");
  return 0;
}
