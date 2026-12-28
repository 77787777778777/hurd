/* Cutting off a file while a program has it mapped.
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

/* maptrunc FILE [ROUNDS].  A file is cut off and grows again, first while a
   thread writes to it through a mapping, then while its pages are being
   written to the disk as well.  What it had past the end must be gone.  A
   fault here ends the file system, so give the test one of its own:

     mke2fs -o hurd IMAGE
     settrans -ac /tmp/m /hurd/ext2fs IMAGE
     maptrunc /tmp/m/file

   Exit status 1 if there were old data, 2 if the file system failed or did
   not answer any more.  */

#include <errno.h>
#include <error.h>
#include <fcntl.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define PAGES 64
#define TIMEOUT 60	/* seconds for one of the two tests */

static int fd;
static size_t page_size, size;
static char *map;
static char buf[1024];

static volatile int stop, syncing;
static __thread sigjmp_buf past_end;

static void
check (int bad, const char *what)
{
  if (bad)
    error (2, errno, "%s", what);
}

static void
sigbus (int sig)
{
  siglongjmp (past_end, 1);
}

static void
late (int sig)
{
  static const char text[] = "the file system does not answer: WRONG\n";

  write (STDOUT_FILENO, text, sizeof text - 1);
  _exit (2);
}

/* Write to one page all the time.  While the file is cut off, this is a
   SIGBUS.  The page comes back at once if it is only taken from memory.  */
static void *
writer (void *arg)
{
  volatile char *page = map + size / 2;

  sigsetjmp (past_end, 1);
  while (! stop)
    *page = 'w';
  return NULL;
}

/* Write to all pages, from the last to the first, so that no block on the disk
   follows that of the page before.  The file system writes them one by one
   then, and the file is cut off between two of them.  */
static void *
syncer (void *arg)
{
  volatile char *pages = map;
  int i;

  sigsetjmp (past_end, 1);
  while (! stop)
    {
      for (i = PAGES - 1; i >= 0; i--)
	pages[i * page_size] = 'w';
      syncing = 1;
      syncfs (fd);
      syncing = 0;
    }
  return NULL;
}

/* Return whether the file has something at OFFSET after it was cut off.  If
   DELAY is not negative, do that so long after the file system was asked to
   write everything.  */
static int
old_data (off_t offset, int delay)
{
  ssize_t n;
  volatile int i;

  memset (buf, 'o', sizeof buf);
  check (pwrite (fd, buf, sizeof buf, offset) != sizeof buf, "pwrite");
  if (delay >= 0)
    {
      while (! syncing)
	sched_yield ();
      for (i = 0; i < delay; i++)
	;
    }
  check (ftruncate (fd, 0) < 0, "ftruncate");
  check (ftruncate (fd, size) < 0, "ftruncate");

  n = pread (fd, buf, sizeof buf, offset);
  /* The thread may have asked for the page while the file was cut off.  The
     kernel keeps the refusal until somebody asks again.  */
  if (n < 0 && errno == EIO)
    n = pread (fd, buf, sizeof buf, offset);
  check (n != sizeof buf, "pread");
  while (n-- > 0)
    if (buf[n])
      return 1;
  return 0;
}

static int
test (const char *name, void *(*meanwhile) (void *), int rounds)
{
  pthread_t thread;
  int i, old = 0;

  alarm (TIMEOUT);
  stop = 0;
  errno = pthread_create (&thread, NULL, meanwhile, NULL);
  check (errno, "pthread_create");
  for (i = 0; i < rounds; i++)
    {
      /* Away from what the thread writes.  */
      old += old_data (size / 2 + sizeof buf,
		       meanwhile == syncer ? i % 64 * 2500 : -1);
      check (fsync (fd) < 0, "fsync");
    }
  stop = 1;
  pthread_join (thread, NULL);
  printf ("%s: old data in %d of %d rounds: %s\n", name, old, rounds,
	  old ? "WRONG" : "right");
  return old != 0;
}

int
main (int argc, char **argv)
{
  int failed, rounds = argc > 2 ? atoi (argv[2]) : 300;

  if (argc < 2)
    error (2, 0, "usage: maptrunc FILE [ROUNDS]");
  setvbuf (stdout, NULL, _IOLBF, 0);
  signal (SIGBUS, sigbus);
  signal (SIGALRM, late);

  page_size = getpagesize ();
  size = PAGES * page_size;
  fd = open (argv[1], O_RDWR | O_CREAT | O_TRUNC, 0600);
  check (fd < 0, argv[1]);
  check (ftruncate (fd, size) < 0, "ftruncate");
  map = mmap (0, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  check (map == MAP_FAILED, "mmap");

  failed = test ("written through a mapping", writer, rounds);
  failed |= test ("on the way to the disk", syncer, rounds);
  return failed;
}
