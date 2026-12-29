/* Kill processes while they wait for a page from the paging space.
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

/* killedwriter MEGABYTES [FILE].  Processes share memory, most of which is in
   the paging space.  They write the same values again that are there, and each
   one is killed while it waits for a page.  Nothing may change by that.

   The memory is anonymous, or the new file FILE, which should be in a tmpfs.

   The pages are pushed out by the use of MEGABYTES of memory, so that must be
   more than is free.  Half as much is shared, and there must be paging space
   for both.  With 1 GB of memory:

     killedwriter 900
     settrans -ac /mnt /hurd/tmpfs 600M; killedwriter 900 /mnt/file

   Exit status 1 if something failed, 2 if the test could not begin.  */

#include <errno.h>
#include <error.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include <mach.h>

/* How many processes are killed.  */
#define KILLS 100

/* How often the pages are pushed out after that.  Only some of them leave the
   memory each time.  */
#define ROUNDS 3

static size_t page_size;
/* The shared memory, and its size in pages.  */
static char *shared;
static size_t pages;

/* The first word of page I.  It holds I + 1.  */
#define WORD(i) (*(volatile size_t *) (shared + (i) * page_size))

/* Let a process use so much memory that our pages have to leave it.  Return
   how many pages have left the memory.  */
static size_t
push_out (size_t megabytes)
{
  struct vm_statistics before, after;
  size_t i, size = megabytes << 20;
  int status;
  pid_t pid;

  vm_statistics (mach_task_self (), &before);
  pid = fork ();
  if (pid < 0)
    error (2, errno, "fork");
  if (pid == 0)
    {
      volatile char *p = mmap (0, size, PROT_READ | PROT_WRITE,
			       MAP_PRIVATE | MAP_ANON, -1, 0);
      if (p == MAP_FAILED)
	error (2, errno, "mmap");
      for (i = 0; i < size; i += page_size)
	p[i] = 1;
      _exit (0);
    }
  if (waitpid (pid, &status, 0) < 0 || status != 0)
    error (2, 0, "the process which uses memory failed");
  vm_statistics (mach_task_self (), &after);
  return after.pageouts - before.pageouts;
}

/* Write the values again that are there, in random order.  Say so on FD after
   the first one: from then on we nearly always wait for a page.  */
static void
write_again (int fd)
{
  size_t i, n;

  for (n = 0;; n++)
    {
      i = random () % pages;
      WORD (i) = i + 1;
      if (n == 0 && write (fd, "", 1) != 1)
	_exit (2);
    }
}

int
main (int argc, char **argv)
{
  size_t megabytes, i, lost = 0;
  int k, fd[2], file = -1;
  pid_t pid;
  char c;

  if (argc < 2 || argc > 3 || !(megabytes = atoi (argv[1])))
    error (2, 0, "usage: killedwriter MEGABYTES [FILE]");
  page_size = getpagesize ();
  pages = (megabytes << 20) / 2 / page_size;
  if (argc == 3)
    {
      file = open (argv[2], O_RDWR | O_CREAT | O_EXCL, 0600);
      if (file < 0 || ftruncate (file, pages * page_size) < 0)
	error (2, errno, "%s", argv[2]);
    }
  shared = mmap (0, pages * page_size, PROT_READ | PROT_WRITE,
		 file < 0 ? MAP_SHARED | MAP_ANON : MAP_SHARED, file, 0);
  if (shared == MAP_FAILED)
    error (2, errno, "mmap");

  for (i = 0; i < pages; i++)
    WORD (i) = i + 1;
  if (push_out (megabytes) < pages / 2)
    error (2, 0, "too few pages have left the memory, give a larger number");

  for (k = 0; k < KILLS; k++)
    {
      srandom (k);
      if (pipe (fd) < 0)
	error (2, errno, "pipe");
      pid = fork ();
      if (pid < 0)
	error (2, errno, "fork");
      if (pid == 0)
	write_again (fd[1]);
      close (fd[1]);
      if (read (fd[0], &c, 1) != 1)
	error (2, 0, "a process has ended before it was killed");
      close (fd[0]);
      kill (pid, SIGKILL);
      waitpid (pid, NULL, 0);
    }
  for (k = 0; k < ROUNDS; k++)
    push_out (megabytes);

  for (i = 0; i < pages; i++)
    lost += WORD (i) != i + 1;
  if (file >= 0)
    unlink (argv[2]);
  printf ("%zu of %zu pages have lost what was in them%s\n", lost, pages,
	  lost ? ": WRONG" : "");
  return lost != 0;
}
