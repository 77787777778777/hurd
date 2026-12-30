/* A store in a memory object is written and read at the right place.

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

/* memstore [DIRECTORY|FILE].  The file, which is in a tmpfs, is used as a
   store through store_open: pieces of a pattern are written through the
   store, one which begins and ends inside a page, one which crosses a
   page and one which crosses the window of eight pages the library maps
   at once, and read back through the store and through the file.  Then a
   store of the same memory object (store->port) with blocks of 512 bytes
   writes and reads the same way, and reads at the beginning of a page
   and inside a page.  Without an argument the file is made in the
   current directory.

   Exit status 1 if something is wrong, 0 if all is right.  */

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

#define SIZE (4 * 1024 * 1024)

static char data[SIZE];
static char got[64 * 1024];
static int failures;

/* Report the result of comparing LEN bytes which were read with WANT.  */
static void
compare (const char *what, const char *where, const char *readp,
	 const char *want, size_t len)
{
  size_t i;

  for (i = 0; i < len; i++)
    if ((unsigned char) readp[i] != (unsigned char) want[i])
      break;
  if (i == len)
    return;
  printf ("%s, read through %s: byte %zu is %02x, should be %02x: WRONG\n",
	  what, where, i, (unsigned char) readp[i],
	  (unsigned char) want[i]);
  failures++;
}

/* Write LEN bytes of what was made for OFFSET at byte OFFSET of STORE,
   whose blocks are of STORE->block_size bytes.  */
static void
write_piece (struct store *store, size_t offset, size_t len,
	     const char *what, const char *name)
{
  size_t amount = 0;
  error_t err = store_write (store, offset / store->block_size,
			     data + offset, len, &amount);

  if (err)
    {
      printf ("%s: writing %zu bytes at %zu through the %s: %s: WRONG\n",
	      what, len, offset, name, strerror (err));
      failures++;
      return;
    }
  if (amount != len)
    {
      printf ("%s: the %s wrote %zu of %zu bytes at %zu: WRONG\n",
	      what, name, amount, len, offset);
      failures++;
    }
}

/* Read LEN bytes at byte OFFSET of STORE through the store and compare
   them with what was written there.  */
static void
check_store (struct store *store, size_t offset, size_t len,
	     const char *what, const char *name)
{
  void *buf = got;
  size_t gotlen = sizeof got;
  error_t err = store_read (store, offset / store->block_size, len,
			    &buf, &gotlen);

  if (err)
    {
      printf ("%s: reading %zu bytes at %zu through %s: %s: WRONG\n",
	      what, len, offset, name, strerror (err));
      failures++;
      return;
    }
  if (gotlen != len)
    {
      printf ("%s: %s gave %zu of %zu bytes at %zu: WRONG\n",
	      what, name, gotlen, len, offset);
      failures++;
      return;
    }
  compare (what, name, buf, data + offset, len);
  if (buf != got)
    munmap (buf, (len + vm_page_size - 1) & ~(vm_page_size - 1));
}

/* Read LEN bytes at byte OFFSET of the file FD and compare them with
   what was written there.  */
static void
check_file (int fd, size_t offset, size_t len, const char *what)
{
  ssize_t n = pread (fd, got, len, offset);

  if (n != (ssize_t) len)
    {
      printf ("%s: reading %zu bytes at %zu through the file: %s: WRONG\n",
	      what, len, offset, n < 0 ? strerror (errno) : "too few bytes");
      failures++;
      return;
    }
  compare (what, "the file", got, data + offset, len);
}

int
main (int argc, char **argv)
{
  static const struct
  {
    size_t offset, len;
    const char *what;
  } pieces[] =
    {
      { 289, 768, "a piece which begins and ends inside a page" },
      { 3712, 1024, "a piece which crosses a page" },
      { 29952, 40000, "a piece which crosses the window of eight pages" },
    };
  static const struct
  {
    size_t offset, len;
    const char *what;
  } blocks[] =
    {
      { 512, 1024, "a piece which begins and ends inside a page" },
      { 3584, 1536, "a piece which crosses a page" },
      { 512, 33792, "a piece which crosses the window of eight pages" },
    };
  char path[1024];
  struct stat st;
  struct store *store, *memstore;
  struct store_run run;
  error_t err;
  int fd, created;
  size_t i;

  if (argc > 2)
    error (2, 0, "usage: memstore [DIRECTORY|FILE]");
  if (argc == 2 && stat (argv[1], &st) == 0 && S_ISDIR (st.st_mode))
    snprintf (path, sizeof path, "%s/memstore", argv[1]);
  else if (argc == 2)
    snprintf (path, sizeof path, "%s", argv[1]);
  else
    snprintf (path, sizeof path, "memstore");

  for (i = 0; i < SIZE; i++)
    data[i] = (char) (i * 37 + (i >> 8) * 11 + 5);

  created = stat (path, &st) < 0;
  fd = open (path, O_RDWR | O_CREAT, 0600);
  if (fd < 0)
    error (2, errno, "%s", path);
  if (fstat (fd, &st) < 0)
    error (2, errno, "stat %s", path);
  if (st.st_size < SIZE && ftruncate (fd, SIZE) < 0)
    error (2, errno, "truncate %s", path);

  err = store_open (path, 0, 0, &store);
  if (err)
    error (2, err, "store_open %s", path);
  if (store->block_size != 1 || strcmp (store->class->name, "memobj") != 0)
    {
      printf ("%s is not a file on a tmpfs (a %s store with blocks of"
	      " %zu bytes): WRONG\n", path, store->class->name,
	      store->block_size);
      return 1;
    }

  /* The store of the file: blocks of one byte.  */
  for (i = 0; i < sizeof pieces / sizeof pieces[0]; i++)
    write_piece (store, pieces[i].offset, pieces[i].len, pieces[i].what,
		 "store");
  for (i = 0; i < sizeof pieces / sizeof pieces[0]; i++)
    {
      check_store (store, pieces[i].offset, pieces[i].len, pieces[i].what,
		   "the store");
      check_file (fd, pieces[i].offset, pieces[i].len, pieces[i].what);
    }

  /* The same memory object as a store with blocks of 512 bytes.  */
  run.start = 0;
  run.length = store->size / 512;
  err = mach_port_mod_refs (mach_task_self (), store->port,
			    MACH_PORT_RIGHT_SEND, +1);
  if (err)
    error (2, err, "mach_port_mod_refs");
  err = store_memobj_create (store->port, 0, 512, &run, 1, &memstore);
  if (err)
    error (2, err, "store_memobj_create");

  for (i = 0; i < sizeof blocks / sizeof blocks[0]; i++)
    write_piece (memstore, blocks[i].offset, blocks[i].len, blocks[i].what,
		 "store with 512-byte blocks");
  for (i = 0; i < sizeof blocks / sizeof blocks[0]; i++)
    {
      check_store (memstore, blocks[i].offset, blocks[i].len,
		   blocks[i].what, "the store with 512-byte blocks");
      check_file (fd, blocks[i].offset, blocks[i].len, blocks[i].what);
    }
  check_store (memstore, vm_page_size, 1024,
	       "a read at the beginning of a page", "the store with 512-byte blocks");
  check_store (memstore, 512, 1024,
	       "a read inside a page", "the store with 512-byte blocks");

  store_free (memstore);
  store_free (store);
  close (fd);
  if (created)
    unlink (path);

  if (failures)
    {
      printf ("%d things are wrong\n", failures);
      return 1;
    }
  printf ("all right\n");
  return 0;
}
