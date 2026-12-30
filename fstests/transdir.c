/* A file_set_translator which fails must not leave a translator behind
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

/* transdir DIRECTORY [ROUNDS].  Ask the file system for a passive and an
   active translator on DIRECTORY at once, as "settrans -ap DIRECTORY
   /hurd/fifo" does.  A directory cannot become a fifo, so this fails.  The
   file system has already noted the active translator then, and must forget
   it: the port goes away with the request, and its name in the file system
   can stand for something else soon.

   Run it as the owner of DIRECTORY.  Exit status 1 if a translator stays, 2
   if the test cannot be made.  */

#include <errno.h>
#include <error.h>
#include <fcntl.h>
#include <hurd.h>
#include <hurd/fs.h>
#include <mach.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int
main (int argc, char **argv)
{
  static const char passive[] = "/hurd/fifo";
  int rounds, i;
  file_t dir;

  if (argc < 2)
    error (2, 0, "usage: transdir DIRECTORY [ROUNDS]");
  rounds = argc > 2 ? atoi (argv[2]) : 100;

  dir = file_name_lookup (argv[1], O_NOTRANS, 0);
  if (dir == MACH_PORT_NULL)
    error (2, errno, "%s", argv[1]);

  for (i = 1; i <= rounds; i++)
    {
      mach_port_t port = mach_reply_port (), control;
      error_t err;

      err = file_set_translator (dir, FS_TRANS_SET, FS_TRANS_SET, 0,
				 passive, sizeof passive,
				 port, MACH_MSG_TYPE_MAKE_SEND);
      mach_port_mod_refs (mach_task_self (), port, MACH_PORT_RIGHT_RECEIVE,
			  -1);
      if (! err)
	error (2, 0, "%s has become a fifo", argv[1]);
      if (i == 1)
	printf ("setting the translator: %s\n", strerror (err));

      /* Without an active translator this gives ENXIO.  */
      err = file_get_translator_cntl (dir, &control);
      if (err != ENXIO)
	{
	  printf ("round %d: asking for the active translator: %s\n", i,
		  strerror (err));
	  return 1;
	}
    }

  printf ("%d rounds: there is no active translator\n", rounds);
  return 0;
}
