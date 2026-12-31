/* Writing small files again and again.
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

/* rewrite [SECONDS].  In a new directory below the current one, several
   processes write small files, each time from the start, close them, and read
   them back.  A file must show what was written last.  When the file system
   forgets which memory object has the pages of a file, it shows what is on
   the disk instead, zeros or something old.

   Exit status 1 if a file had something else in it, 2 if the test could not
   be done or the file system did not answer any more.  */

#include <errno.h>
#include <error.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define PROCESSES 8
#define FILES 8

static char dir[] = "rwXXXXXX";	/* a FAT file system takes this, too */
static unsigned long *turns;	/* of each process, in shared memory */

static void
check (int bad, const char *what)
{
  if (bad)
    error (2, errno, "%s", what);
}

static void
late (int sig)
{
  static const char text[] = "the file system does not answer: WRONG\n";

  write (STDOUT_FILENO, text, sizeof text - 1);
  _exit (2);
}

/* The name of file F of process P, and what is in it after TURN.  */
static void
describe (char *name, char *text, int p, int f, unsigned long turn)
{
  sprintf (name, "%s/%d-%d", dir, p, f);
  sprintf (text, "file %d of process %d, turn %lu\n", f, p, turn);
}

/* Write and read back all files of process P until END.  */
static int
work (int p, time_t end)
{
  char name[64], text[64], got[256];
  unsigned long turn;
  size_t len;
  ssize_t n, i;
  int f, fd;

  for (turn = 1; time (NULL) < end; turn++)
    {
      for (f = 0; f < FILES; f++)
	{
	  describe (name, text, p, f, turn);
	  len = strlen (text);
	  fd = open (name, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	  check (fd < 0, "open to write");
	  check (write (fd, text, len) != len, "write");
	  check (close (fd) < 0, "close");
	}

      for (f = 0; f < FILES; f++)
	{
	  describe (name, text, p, f, turn);
	  len = strlen (text);
	  fd = open (name, O_RDONLY);
	  check (fd < 0, "open to read");
	  n = read (fd, got, sizeof got);
	  check (n < 0, "read");
	  close (fd);
	  if (n == len && memcmp (got, text, len) == 0)
	    continue;

	  for (i = 0; i < n && ! got[i]; i++)
	    ;
	  printf ("file %d of process %d, turn %lu: %zu bytes written, "
		  "%zd read, %s: WRONG\n", f, p, turn, len, n,
		  i == n ? "all zeros" : "with something else in them");
	  return 1;
	}
      turns[p] = turn;
    }

  return 0;
}

int
main (int argc, char **argv)
{
  int seconds = argc > 1 ? atoi (argv[1]) : 20;
  char name[64], text[64];
  unsigned long all = 0;
  int p, f, status, failed = 0;
  time_t end;
  pid_t pid;

  setvbuf (stdout, NULL, _IOLBF, 0);
  signal (SIGALRM, late);
  alarm (seconds + 60);

  turns = mmap (NULL, PROCESSES * sizeof *turns, PROT_READ | PROT_WRITE,
		MAP_SHARED | MAP_ANONYMOUS, -1, 0);
  check (turns == MAP_FAILED, "mmap");
  check (mkdtemp (dir) == NULL, "mkdtemp");

  end = time (NULL) + seconds;
  for (p = 0; p < PROCESSES; p++)
    {
      pid = fork ();
      check (pid < 0, "fork");
      if (pid == 0)
	exit (work (p, end));
    }

  while (wait (&status) > 0)
    if (! WIFEXITED (status) || WEXITSTATUS (status) > 1)
      failed = 2;
    else if (WEXITSTATUS (status) && ! failed)
      failed = 1;

  for (p = 0; p < PROCESSES; p++)
    {
      all += turns[p];
      for (f = 0; f < FILES; f++)
	{
	  describe (name, text, p, f, 0);
	  unlink (name);
	}
    }
  rmdir (dir);

  if (! failed)
    printf ("%d processes wrote %d files each and read them back, "
	    "%lu times in all: ok\n", PROCESSES, FILES, all);
  return failed;
}
