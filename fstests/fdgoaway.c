/* A translator must not go away while a port to it is open.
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

   You should have received a copy of the GNU General Public License
   along with the GNU Hurd; see the file COPYING.  If not, write to the Free
   Software Foundation, 675 Mass Ave, Cambridge, MA 02139, USA.  */

/* fdgoaway NODE.  NODE is a node with an active translator which counts the
   users of its node and refuses to go away while there are any.

   Open NODE, duplicate the port with io_duplicate, let the duplicate go,
   and then ask the translator to go away without force: it must answer
   EBUSY as long as the first port is open.  Exit status 1 if it went away
   or if something else went wrong, 0 if it refused as it should.  */

#include <errno.h>
#include <error.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <hurd.h>
#include <mach.h>
#include <hurd/io.h>
#include <hurd/fsys.h>

int
main (int argc, char **argv)
{
  error_t err;
  int fd;
  io_t port, dup;
  fsys_t cntl;

  if (argc != 2)
    error (2, 0, "usage: fdgoaway NODE");

  fd = open (argv[1], O_RDONLY);
  if (fd < 0)
    error (2, errno, "%s", argv[1]);

  port = getdport (fd);
  if (port == MACH_PORT_NULL)
    error (2, errno, "%s: getdport", argv[1]);

  /* A second port to the same open file, and it goes at once.  */
  err = io_duplicate (port, &dup);
  if (err)
    error (2, err, "io_duplicate");
  err = mach_port_deallocate (mach_task_self (), dup);
  if (err)
    error (2, err, "deallocating the duplicate");

  err = file_getcontrol (port, &cntl);
  if (err)
    error (2, err, "file_getcontrol");

  err = fsys_goaway (cntl, 0);
  if (err == EBUSY)
    {
      printf ("the translator stays: EBUSY\n");
      return 0;
    }

  printf ("fsys_goaway without force: %s - the translator went away"
	  " while its node was open\n", err ? strerror (err) : "no error");
  return 1;
}
