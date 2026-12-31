/* A fifo is no directory, and an open which wants one does not wait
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

   You should have received a copy of the GNU General Public License along
   with the GNU Hurd; see the file COPYING.  If not, write to the Free
   Software Foundation, 675 Mass Ave, Cambridge, MA 02139, USA.  */

/* fifodir DIRECTORY.  Make a fifo in DIRECTORY and open it as a directory,
   which mv does to find out whether its last argument is one.  Nobody else has
   the fifo open, so an open for reading or writing would wait for ever.  These
   must fail at once instead.

   Exit status 1 if one waits or gives another answer, 2 if the test cannot be
   made.  */

#include <errno.h>
#include <error.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define SECONDS 5

static const struct
{
  const char *what, *name;
  int flags;
} opens[] =
{
  { "O_RDONLY | O_DIRECTORY", "fifodir.fifo", O_RDONLY | O_DIRECTORY },
  { "a slash, O_RDONLY", "fifodir.fifo/", O_RDONLY },
  { "a slash, O_WRONLY", "fifodir.fifo/", O_WRONLY },
  { "a slash, O_RDWR", "fifodir.fifo/", O_RDWR },
};

int
main (int argc, char **argv)
{
  int i, status, failed = 0;
  pid_t pid;

  if (argc != 2)
    error (2, 0, "usage: fifodir DIRECTORY");
  if (chdir (argv[1]))
    error (2, errno, "%s", argv[1]);
  unlink (opens[0].name);
  if (mkfifo (opens[0].name, 0600))
    error (2, errno, "mkfifo");

  for (i = 0; i < sizeof opens / sizeof *opens; i++)
    {
      pid = fork ();
      if (pid < 0)
	error (2, errno, "fork");
      if (pid == 0)
	{
	  alarm (SECONDS);
	  if (open (opens[i].name, opens[i].flags) >= 0)
	    _exit (0);
	  _exit (errno == ENOTDIR ? 1 : 2);
	}
      if (waitpid (pid, &status, 0) != pid)
	error (2, errno, "waitpid");

      printf ("%-24s", opens[i].what);
      if (WIFSIGNALED (status) && WTERMSIG (status) == SIGALRM)
	printf ("waits\n");
      else if (WIFSIGNALED (status))
	printf ("%s\n", strsignal (WTERMSIG (status)));
      else
	printf ("%s\n", WEXITSTATUS (status) == 1 ? "ok"
		: WEXITSTATUS (status) == 0 ? "opens it" : "another error");
      failed |= ! WIFEXITED (status) || WEXITSTATUS (status) != 1;
    }

  unlink (opens[0].name);
  return failed;
}
