/* What a file system hands out for the contents of a file.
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

/* filemap FILE [PART...].  Without a PART, all of them are done:

   read, map, storage: FILE is read, mapped and asked for its storage 70000
     times.  The kernel counts at most 65534 references to a port right, so a
     file system which keeps one each time cannot do that.
   new: New files FILE.new are written and asked for their storage at the same
     time.  What was written must be there afterwards.
   control: The control port of the file system is asked for its storage.
     That is an error, but the file system must live.

   tmpfs died in each of them, and all its files were gone: give the test a
   file system of its own.

     settrans -ac /tmp/m /hurd/tmpfs 1M
     filemap /tmp/m/file

   Exit status 1 if something failed, 2 if the test could not begin.  */

#include <errno.h>
#include <error.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <hurd.h>
#include <hurd/fd.h>
#include <hurd/fs.h>
#include <hurd/fsys.h>

#define TIMES 70000
#define NEW_FILES 500

static size_t page_size;
static int fd, new_fd;
static pthread_barrier_t barrier;

static char
value (size_t offset)
{
  return offset * 7 + 1;
}

static error_t
read_byte (int i)
{
  off_t offset = i % page_size;
  char c;

  if (pread (fd, &c, 1, offset) != 1)
    return errno ?: EIO;
  return c == value (offset) ? 0 : EGRATUITOUS;
}

static error_t
map (int i)
{
  size_t offset = i % page_size;
  char *p = mmap (0, page_size, PROT_READ, MAP_SHARED, fd, 0), c;

  if (p == MAP_FAILED)
    return errno;
  c = p[offset];
  munmap (p, page_size);
  return c == value (offset) ? 0 : EGRATUITOUS;
}

static error_t
storage_info (file_t file)
{
  mach_port_t port_buf[4], *ports = port_buf;
  int int_buf[16], *ints = int_buf;
  loff_t offset_buf[4], *offsets = offset_buf;
  char data_buf[64], *data = data_buf;
  mach_msg_type_number_t nports = 4, nints = 16, noffsets = 4, ndata = 64, i;
  error_t err;

  err = file_get_storage_info (file, &ports, &nports, &ints, &nints,
			       &offsets, &noffsets, &data, &ndata);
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

static error_t
ask_storage (int i)
{
  return HURD_DPORT_USE (fd, storage_info (port));
}

static int
result (const char *name, int done, error_t err)
{
  printf ("%s: %d times", name, done);
  if (err)
    printf (", then %s: WRONG\n",
	    err == EGRATUITOUS ? "other data" : strerror (err));
  else
    puts (": right");
  return err != 0;
}

static void *
ask_new_files (void *arg)
{
  int i;

  for (i = 0; i < NEW_FILES; i++)
    {
      pthread_barrier_wait (&barrier);
      HURD_DPORT_USE (new_fd, storage_info (port));
      pthread_barrier_wait (&barrier);
    }
  return NULL;
}

/* Write to new files while somebody asks for their storage.  */
static int
new_files (const char *file)
{
  pthread_t asker;
  int i, lost = 0;
  error_t err = 0;
  char *name, c;

  if (asprintf (&name, "%s.new", file) < 0)
    error (2, errno, "asprintf");
  pthread_barrier_init (&barrier, NULL, 2);
  errno = pthread_create (&asker, NULL, ask_new_files, NULL);
  if (errno)
    error (2, errno, "pthread_create");
  for (i = 0; i < NEW_FILES; i++)
    {
      unlink (name);
      new_fd = open (name, O_RDWR | O_CREAT | O_EXCL, 0600);
      if (new_fd < 0 && !err)
	err = errno;
      pthread_barrier_wait (&barrier);
      pwrite (new_fd, "x", 1, 0);
      pthread_barrier_wait (&barrier);
      lost += pread (new_fd, &c, 1, 0) != 1 || c != 'x';
      close (new_fd);
    }
  pthread_join (asker, NULL);
  unlink (name);
  if (err)
    printf ("new files: %s: WRONG\n", strerror (err));
  else
    printf ("new files: %d of %d lost what was written: %s\n", lost, i,
	    lost ? "WRONG" : "right");
  return err || lost;
}

static int
test (const char *name, error_t (*use) (int), int times)
{
  error_t err = 0;
  int i;

  for (i = 0; i < times && !err; i++)
    err = use (i);
  return result (name, i, err);
}

/* A port of the file system which is no file has no storage either.  */
static int
ask_control (void)
{
  mach_port_t control;
  error_t err = HURD_DPORT_USE (fd, file_getcontrol (port, &control));

  if (err)
    {
      printf ("no control port: %s\n", strerror (err));
      return 0;
    }
  err = storage_info (control);
  printf ("storage of the control port: %s\n",
	  err ? strerror (err) : "an answer");
  return test ("read after that", read_byte, 1);
}

int
main (int argc, char **argv)
{
  static const char *const all[] = { "read", "map", "storage", "new",
				     "control" };
  int i, failed = 0;
  char *buf;

  if (argc < 2)
    error (2, 0, "usage: filemap FILE [PART...]");
  setvbuf (stdout, NULL, _IOLBF, 0);
  /* Go on when the file system has died.  */
  signal (SIGLOST, SIG_IGN);

  page_size = getpagesize ();
  buf = malloc (page_size);
  for (i = 0; i < page_size; i++)
    buf[i] = value (i);
  fd = open (argv[1], O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd < 0 || write (fd, buf, page_size) != page_size || close (fd) < 0
      || (fd = open (argv[1], O_RDONLY)) < 0)
    error (2, errno, "%s", argv[1]);

  for (i = 0; i < (argc > 2 ? argc - 2 : 5); i++)
    {
      const char *part = argc > 2 ? argv[i + 2] : all[i];

      if (!strcmp (part, "read"))
	failed |= test ("read", read_byte, TIMES);
      else if (!strcmp (part, "map"))
	failed |= test ("mapped", map, TIMES);
      else if (!strcmp (part, "storage"))
	failed |= test ("asked for the storage", ask_storage, TIMES);
      else if (!strcmp (part, "new"))
	failed |= new_files (argv[1]);
      else if (!strcmp (part, "control"))
	failed |= ask_control ();
      else
	error (2, 0, "no such part: %s", part);
    }
  return failed;
}
