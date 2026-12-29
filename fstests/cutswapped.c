/* Cut files off while their pages are in the paging space.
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

/* cutswapped DIRECTORY MEGABYTES.  The pages of a file in a tmpfs belong to
   the default pager.  Files are cut off when their pages are in the paging
   space, or on the way there.  What is left must still be there, and what is
   new when a file grows again must be zeros.

   The pages are pushed out by the use of MEGABYTES of memory, so that must be
   more than is free, and there must be that much paging space:

     settrans -ac /tmp/m /hurd/tmpfs 1100M
     cutswapped /tmp/m 1000

   At the end a file is cut to nothing.  The default pager could die of that,
   and the machine stops then.

   Exit status 1 if something failed, 2 if the test could not begin.  */

#include <errno.h>
#include <error.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include <mach.h>

/* The default pager keeps the places of a larger file in blocks of 64.  */
#define BLOCK 64
#define PAGES (16 * BLOCK)
/* For the file whose pages are still on their way: how often it is cut off,
   its pages, and those which are left free for it.  */
#define ROUNDS 8
#define LEAVING (256 * BLOCK)
#define ROOM (128 * BLOCK)

struct file
{
  const char *name;
  int fd;
  int size;			/* in pages */
  long page[PAGES];		/* the first word of each page */
};

static size_t page_size;
static long *buf;

static void
put (struct file *f, int page, long value)
{
  buf[0] = value;
  if (pwrite (f->fd, buf, page_size, page * page_size) != page_size)
    error (2, errno, "%s: write", f->name);
  f->page[page] = value;
  if (f->size <= page)
    f->size = page + 1;
}

static void
create (struct file *f, const char *directory, const char *name)
{
  char *path;
  int i;

  if (asprintf (&path, "%s/%s", directory, name) < 0)
    error (2, errno, "asprintf");
  f->name = name;
  f->fd = open (path, O_RDWR | O_CREAT | O_TRUNC, 0600);
  if (f->fd < 0)
    error (2, errno, "%s", path);
  unlink (path);
  free (path);
  for (i = 0; i < PAGES; i++)
    put (f, i, i + 1);
}

static void
cut (struct file *f, int size)
{
  if (ftruncate (f->fd, size * page_size) < 0)
    error (2, errno, "%s: ftruncate", f->name);
  for (f->size = size; size < PAGES; size++)
    f->page[size] = 0;
}

static void
use (size_t megabytes)
{
  size_t i, size = megabytes << 20;
  char *p;

  p = mmap (0, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  if (p == MAP_FAILED)
    error (2, errno, "mmap");
  for (i = 0; i < size; i += page_size)
    p[i] = 1;
  munmap (p, size);
}

/* Use so much memory that everything else has to leave it.  */
static void
push_out (size_t megabytes)
{
  struct vm_statistics before, after;

  vm_statistics (mach_task_self (), &before);
  use (megabytes);
  vm_statistics (mach_task_self (), &after);
  if (after.pageouts - before.pageouts < 3 * PAGES)
    error (2, 0, "only %d pages left the memory, give a larger number",
	   (int) (after.pageouts - before.pageouts));
}

static int
look (struct file *f)
{
  int i, lost = 0, old = 0;

  for (i = 0; i < f->size; i++)
    {
      if (pread (f->fd, buf, page_size, i * page_size) != page_size)
	error (1, errno, "%s: page %d: read", f->name, i);
      if (buf[0] != f->page[i])
	f->page[i] ? lost++ : old++;
    }
  if (lost || old)
    printf ("%s: of %d pages %d are lost and %d have old data: WRONG\n",
	    f->name, f->size, lost, old);
  else
    printf ("%s: right\n", f->name);
  return lost || old;
}

/* Keep nearly all memory that is free in use until PARENT has ended.  */
static void
hold_memory (pid_t parent)
{
  struct vm_statistics stat;
  size_t i, size;
  char *p;

  vm_statistics (mach_task_self (), &stat);
  size = stat.free_count * page_size;
  if (size <= ROOM * page_size)
    error (2, 0, "too little memory is free");
  size -= ROOM * page_size;
  p = mmap (0, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  if (p == MAP_FAILED)
    error (2, errno, "mmap");
  while (getppid () == parent)
    for (i = 0; i < size; i += page_size)
      p[i]++;
}

/* Write a file for which there is no room in the memory, and cut it off at
   once.  Then its pages are still on their way out, and some arrive in the
   paging space after the cut.  These are only a few, so do it several
   times.  */
static int
cut_while_leaving (const char *directory)
{
  const size_t block = BLOCK * page_size;
  int i, j, round, fd, wrong = 0;
  pid_t parent = getpid (), child;
  char *path;

  if (asprintf (&path, "%s/leaving", directory) < 0)
    error (2, errno, "asprintf");
  fd = open (path, O_RDWR | O_CREAT | O_TRUNC, 0600);
  if (fd < 0)
    error (2, errno, "%s", path);
  unlink (path);
  free (path);

  child = fork ();
  if (child < 0)
    error (2, errno, "fork");
  if (child == 0)
    {
      hold_memory (parent);
      _exit (0);
    }

  sleep (3);
  for (round = 0; round < ROUNDS; round++)
    {
      for (i = 0; i < LEAVING; i++)
	{
	  buf[0] = i + 1;
	  if (pwrite (fd, buf, page_size, i * page_size) != page_size)
	    error (2, errno, "write");
	}
      if (ftruncate (fd, block) < 0 || ftruncate (fd, LEAVING * page_size) < 0)
	error (2, errno, "ftruncate");

      for (i = 0; i < LEAVING; i += BLOCK)
	{
	  if (pread (fd, buf, block, i * page_size) != block)
	    error (1, errno, "page %d: read", i);
	  for (j = 0; j < BLOCK; j++)
	    wrong += buf[j * page_size / sizeof *buf] != (i ? 0 : j + 1);
	}
    }
  kill (child, SIGKILL);
  waitpid (child, NULL, 0);
  close (fd);
  if (wrong)
    printf ("cut while it is written out: %d of %d * %d pages are not zeros:"
	    " WRONG\n", wrong, ROUNDS, LEAVING);
  else
    puts ("cut while it is written out: right");
  return wrong != 0;
}

int
main (int argc, char **argv)
{
  static struct file whole, part, nothing;
  size_t megabytes;
  int failed;

  if (argc != 3 || !(megabytes = atoi (argv[2])))
    error (2, 0, "usage: cutswapped DIRECTORY MEGABYTES");
  setvbuf (stdout, NULL, _IOLBF, 0);
  page_size = getpagesize ();
  buf = calloc (BLOCK, page_size);
  if (buf == NULL)
    error (2, errno, "calloc");

  create (&whole, argv[1], "cut to whole blocks");
  create (&part, argv[1], "cut inside a block");
  create (&nothing, argv[1], "cut to nothing");
  push_out (megabytes);

  cut (&whole, PAGES - BLOCK / 2);
  cut (&whole, PAGES / 2);

  /* One page at the end of the block, and the pages before it are new.  */
  cut (&part, BLOCK + BLOCK / 2);
  put (&part, 2 * BLOCK - 1, -1);
  push_out (megabytes);

  failed = look (&whole);
  failed |= look (&part);
  close (whole.fd);
  close (part.fd);
  failed |= cut_while_leaving (argv[1]);

  puts ("a file is cut to nothing now");
  cut (&nothing, 0);
  put (&nothing, BLOCK, -1);
  failed |= look (&nothing);
  return failed;
}
