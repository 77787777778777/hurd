/* libdiskfs implementation of fs.defs: file_syncfs
   Copyright (C) 1992, 1993, 1994, 1995, 1996 Free Software Foundation

   This program is free software; you can redistribute it and/or
   modify it under the terms of the GNU General Public License as
   published by the Free Software Foundation; either version 2, or (at
   your option) any later version.

   This program is distributed in the hope that it will be useful, but
   WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
   General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with this program; if not, write to the Free Software
   Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA. */

#include "priv.h"
#include "fs_S.h"
#include <hurd/fsys.h>

/* Implement file_syncfs as described in <hurd/fs.defs>. */
kern_return_t
diskfs_S_file_syncfs (struct protid *cred,
		      int wait,
		      int dochildren)
{
  error_t err = 0;

  if (!cred)
    return EOPNOTSUPP;

  if (dochildren)
    {
      char *n = NULL;
      size_t n_len = 0;
      mach_port_t *c;
      size_t c_count, i;

      err = fshelp_get_active_translators (&n, &n_len, &c, &c_count);
      if (err)
	return err;
      free(n);

      for (i = 0; i < c_count; i++)
	{
	  error_t cerr = fsys_syncfs (c[i], wait, 1);

	  if (cerr && !err)
	    err = cerr;
	}

      free(c);
    }

  if (diskfs_synchronous)
    wait = 1;

  if (! diskfs_readonly)
    {
      /* First error wins: a child translator failure recorded above
	 must not be overwritten by a successful sync of this
	 filesystem, and hypermetadata is only marked clean when every
	 sync in the tree succeeded. */
      error_t serr = diskfs_sync_everything (wait);

      if (serr && !err)
	err = serr;
      else if (!err)
	err = diskfs_set_hypermetadata (wait, 0);
      if (err)
	return err;
    }

  return err;
}
