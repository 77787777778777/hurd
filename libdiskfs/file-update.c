/* Default error-returning file update hook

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
   Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA. */

#include "diskfs.h"

/* Weak default for diskfs_file_update_error: delegate to the
   filesystem's void diskfs_file_update and report success, so
   filesystems defining only the void form keep linking with
   their historical error-discarding behavior.  Filesystems
   that capture writeback errors define the strong form. */
error_t __attribute__ ((weak))
diskfs_file_update_error (struct node *np, int wait)
{
  diskfs_file_update (np, wait);
  return 0;
}
