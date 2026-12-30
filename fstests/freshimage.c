/* A file which was just written must read back through its store.

   Copyright (C) 2026 Free Software Foundation, Inc.

   This file is part of the GNU Hurd.

   The GNU Hurd is free software; you can redistribute it and/or modify
   it under the terms of the GNU General Public License as published by
   the Free Software Foundation; either version 2, or (at your option)
   any later version.

   The GNU Hurd is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with the GNU Hurd; see the file COPYING.  If not, write to the
   Free Software Foundation, 675 Mass Ave, Cambridge, MA 02139, USA.  */

/* freshimage DIRECTORY: makes a file in DIRECTORY, writes to it, and at
   once asks the file system for its storage (file_get_storage_info, as
   storeinfo does) and reads through the store made of it: what the store
   gives back must be what was written.

   Exit status 1 on failure, 0 if all went well.  */

#include <errno.h>
#include <error.h>
#include <fcntl.h>
#include <hurd.h>
#include <hurd/store.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define SIZE (64 * 1024)

int
main (int argc, char **argv)
{
  static char written[SIZE];
  static char from_store[SIZE];
  char path[1024];
  void *data = from_store;
  char *buf;
  size_t len = SIZE;
  struct store *store;
  file_t file;
  error_t err;
  int fd, i;

  if (argc != 2)
    error (2, 0, "usage: freshimage DIRECTORY");
  if (chdir (argv[1]) < 0)
    error (2, errno, "%s", argv[1]);

  snprintf (path, sizeof path, "freshimage");
  unlink (path);
  fd = open (path, O_RDWR | O_CREAT | O_EXCL, 0600);
  if (fd < 0)
    error (2, errno, "%s", path);

  /* Each run writes its own bytes: a block which a former file left on the
     disk must not read as what this one wrote.  */
  for (i = 0; i < SIZE; i++)
    written[i] = (char) (i * 31 + i / 512 + 7 + getpid ());
  if (write (fd, written, SIZE) != SIZE)
    error (2, errno, "write");

  /* The store of the file as it is now; nothing was synced.  */
  file = getdport (fd);
  if (file == MACH_PORT_NULL)
    error (2, errno, "getdport");
  err = store_create (file, 0, 0, &store);
  if (err)
    error (2, err, "store_create");
  err = store_read (store, 0, SIZE, &data, &len);
  if (err)
    error (2, err, "store_read");
  buf = data;

  if (len != SIZE)
    {
      printf ("the store gave %zu bytes of %d: WRONG\n", len, SIZE);
      return 1;
    }
  for (i = 0; i < SIZE; i++)
    if (buf[i] != written[i])
      break;
  if (i < SIZE)
    {
      printf ("byte %d of the store is %02x, written %02x: WRONG\n",
	      i, (unsigned char) buf[i], (unsigned char) written[i]);
      printf ("the first bytes of the store: ");
      for (i = 0; i < 16; i++)
	printf (" %02x", (unsigned char) buf[i]);
      printf ("\nthe first bytes written:    ");
      for (i = 0; i < 16; i++)
	printf (" %02x", (unsigned char) written[i]);
      printf ("\n");
      return 1;
    }
  printf ("the store of the file reads what was written: right\n");

  if (data != from_store)
    munmap (data, len);
  store_free (store);
  close (fd);
  unlink (path);
  return 0;
}
