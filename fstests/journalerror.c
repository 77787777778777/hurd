/* An error of the journal of an ext2 file system: writing fails, and the
   file system must go on to read without hanging.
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

/* journalerror DIRECTORY.  DIRECTORY is a directory on an ext2 file system
   with a journal whose store has no room to write.  This writes files in it,
   with some data, and syncs them, until an error appears.  That error makes
   the journal stop writing, and the file system read-only.

   An ext2 file system with a journal in a file of another ext2 file system,
   which is filled:

     dd if=/dev/zero of=vol bs=1M count=0 seek=128
     mke2fs -q -F -o hurd -b 4096 vol
     settrans -ac v /hurd/ext2fs $PWD/vol
     dd if=/dev/zero of=v/disk bs=1M count=0 seek=96
     mke2fs -q -F -j -o hurd -b 4096 -E lazy_journal_init=1 v/disk
     dd if=/dev/zero of=v/fill bs=1M count=110
     settrans -ac d /hurd/ext2fs $PWD/v/disk
     mkdir -m 1777 d/tmp
     journalerror d/tmp

   After the error, writing must give "Read-only file system" within a few
   seconds, reading must still work, and nothing may hang.

   Exit status 0 if everything is so, 1 if not, 2 if the test cannot begin.
   It ends with SIGALRM if the file system does not answer in time.  */

#include <dirent.h>
#include <errno.h>
#include <error.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* How long the file system may take until writing says "Read-only file
   system".  The next commit comes within five seconds and finds it out.  */
#define RO_SECONDS 30

/* How long any step may take before SIGALRM ends the process.  */
#define ALARM_SECONDS 40

/* The data of the files.  */
static const char data[] = "journalerror: the data of the file\n";

static double
now (void)
{
  struct timespec ts;

  clock_gettime (CLOCK_MONOTONIC, &ts);
  return ts.tv_sec + ts.tv_nsec / 1e9;
}

/* Write the file NAME with the LEN bytes at DATA and sync it.  Return 0 or
   the error.  */
static int
write_sync (const char *name, const char *data, size_t len)
{
  int fd = open (name, O_CREAT | O_TRUNC | O_WRONLY, 0600);
  int err = 0;
  ssize_t n;

  if (fd < 0)
    return errno;
  n = write (fd, data, len);
  if (n < 0)
    err = errno;
  else if ((size_t) n != len)
    err = EIO;
  else if (fsync (fd))
    err = errno;
  if (close (fd) && ! err)
    err = errno;
  return err;
}

/* Read the file NAME into BUF of SIZE; return how many bytes, or -1 with
   errno set.  */
static ssize_t
read_file (const char *name, char *buf, size_t size)
{
  int fd = open (name, O_RDONLY);
  size_t n = 0;
  ssize_t r;

  if (fd < 0)
    return -1;
  while (n < size)
    {
      r = read (fd, buf + n, size - n);
      if (r < 0)
	{
	  int mark = errno;
	  close (fd);
	  errno = mark;
	  return -1;
	}
      if (r == 0)
	break;
      n += r;
    }
  close (fd);
  return n;
}

int
main (int argc, char **argv)
{
  char name[64], buf[sizeof data];
  int i, err;
  double start;
  ssize_t n;
  DIR *d;
  struct dirent *e;
  int entries;

  if (argc != 2)
    error (2, 0, "usage: journalerror DIRECTORY");
  if (chdir (argv[1]))
    error (2, errno, "%s", argv[1]);

  alarm (ALARM_SECONDS);
  err = write_sync ("journalerror.first", data, sizeof data - 1);
  if (err)
    error (2, err, "cannot write a file at the start");

  /* Write files and sync them until an error appears.  Together they can
     take a minute or more, so each has its own time.  */
  for (i = 0; ; i++)
    {
      alarm (ALARM_SECONDS);
      snprintf (name, sizeof name, "journalerror.%d", i);
      err = write_sync (name, data, sizeof data - 1);
      if (err)
	break;
      if (i >= 100000)
	error (2, 0, "no error appeared after %d files", i);
    }
  printf ("after %d files: %s\n", i, strerror (err));

  /* Writing now must give "Read-only file system", a few seconds at most.  */
  alarm (0);
  start = now ();
  for (;;)
    {
      alarm (RO_SECONDS);
      err = write_sync ("journalerror.after", data, sizeof data - 1);
      alarm (0);
      if (err == EROFS)
	break;
      if (now () - start > RO_SECONDS)
	error (1, 0, "writing gave %s after %d seconds, not Read-only file "
	       "system", err ? strerror (err) : "no error", RO_SECONDS);
    }
  printf ("writing: Read-only file system after %.2f seconds\n",
	  now () - start);

  /* Reading must still work: the file written first, and the directory.  */
  alarm (ALARM_SECONDS);
  n = read_file ("journalerror.first", buf, sizeof buf);
  if (n < 0)
    error (1, errno, "cannot read journalerror.first");
  if ((size_t) n != sizeof data - 1 || memcmp (buf, data, n) != 0)
    error (1, 0, "journalerror.first holds %zd bytes, not the data written",
	   n);

  d = opendir (".");
  if (! d)
    error (1, errno, "cannot read the directory");
  entries = 0;
  while ((e = readdir (d)))
    if (e->d_name[0] != '.')
      entries++;
  if (closedir (d))
    error (1, errno, "cannot close the directory");
  /* i files were written and synced, and journalerror.first.  The file
     of the write that failed, and journalerror.after, may have been
     made before the file system became read-only: more entries are
     fine, fewer are not.  */
  if (entries < i + 1)
    error (1, 0, "the directory has %d entries, fewer than %d", entries,
	   i + 1);

  printf ("journalerror: read-only, and %d files can be read\n", entries);
  return 0;
}
