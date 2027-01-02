/* Taking away a paging partition which the default pager does not have.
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

/* swapoffunknown FIRST SECOND OTHER

   swapoff of a store which the default pager does not know must fail and
   must leave the partitions which are there alone.  The pager looked for
   the name in the list of its partitions and, when it was not there, went on
   with the last slot of that list: with two partitions it took the second
   one for the name and marked it going away, and then the check of the slot
   number stopped the default pager for good.

   FIRST and SECOND are two stores to page to, OTHER one which was never
   added; the test adds FIRST and SECOND, has OTHER refused, then takes FIRST
   away and SECOND must still be listed with its size, and then takes SECOND
   away.  No other store is touched: a store has to be given, and without
   three arguments the test cannot begin.

   Exit status 1 if something failed, 2 if the test could not begin.  */

#include <errno.h>
#include <error.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/* Run the program ARGV, with what it writes to its standard output and
   error read into OUT (at most OUTSIZE bytes, always ended by a zero).
   Return its exit status, or -1 if it did not end with exit.  */
static int
run (char *const argv[], char *out, size_t outsize)
{
  int fds[2];
  pid_t pid;
  int status;
  ssize_t n;
  size_t len = 0;

  if (pipe (fds) < 0)
    error (2, errno, "pipe");
  pid = fork ();
  if (pid < 0)
    error (2, errno, "fork");
  if (pid == 0)
    {
      close (fds[0]);
      if (dup2 (fds[1], 1) < 0 || dup2 (fds[1], 2) < 0)
	_exit (127);
      close (fds[1]);
      execvp (argv[0], argv);
      _exit (127);
    }
  close (fds[1]);
  while (len + 1 < outsize
	 && (n = read (fds[0], out + len, outsize - 1 - len)) > 0)
    len += n;
  out[len] = 0;
  close (fds[0]);
  if (waitpid (pid, &status, 0) < 0)
    error (2, errno, "waitpid");
  if (!WIFEXITED (status))
    return -1;
  return WEXITSTATUS (status);
}

/* Look in OUT, the answer of swapon -S, for the line of the store NAME, and
   copy it to LINE (at most LINESIZE bytes, ended by a zero).  Return 1 when
   there is one.  */
static int
listed (const char *out, const char *name, char *line, size_t linesize)
{
  size_t namelen = strlen (name);
  const char *p = out;

  while (*p)
    {
      const char *end = strchr (p, '\n');
      size_t len;

      if (end == NULL)
	end = p + strlen (p);
      len = end - p;
      if (len > namelen && memcmp (p, name, namelen) == 0
	  && (p[namelen] == '\t' || p[namelen] == ' '))
	{
	  if (len >= linesize)
	    len = linesize - 1;
	  memcpy (line, p, len);
	  line[len] = 0;
	  return 1;
	}
      p = *end ? end + 1 : end;
    }
  return 0;
}

int
main (int argc, char *argv[])
{
  const char *first, *second, *other;
  char *swapon[] = { "swapon", "-n", NULL, NULL };
  char *swapoff[] = { "swapoff", "-n", NULL, NULL };
  char *show[] = { "swapon", "-S", NULL };
  char out[2048];
  char first_line[256], second_line[256], now_line[256];
  int failed = 0;
  int status;

  if (argc != 4)
    error (2, 0, "usage: swapoffunknown FIRST SECOND OTHER");
  first = argv[1];
  second = argv[2];
  other = argv[3];

  swapon[2] = (char *) first;
  status = run (swapon, out, sizeof out);
  if (status != 0)
    error (2, 0, "could not page to %s: swapon gave %d and said \"%s\"",
	   first, status, out);
  swapon[2] = (char *) second;
  status = run (swapon, out, sizeof out);
  if (status != 0)
    error (2, 0, "could not page to %s: swapon gave %d and said \"%s\"",
	   second, status, out);

  /* Both are listed, with a size.  */
  out[0] = 0;
  status = run (show, out, sizeof out);
  if (status != 0
      || !listed (out, first, first_line, sizeof first_line)
      || !listed (out, second, second_line, sizeof second_line))
    {
      printf ("swapon -S does not list %s and %s after both were added: "
	      "%s\n", first, second, out);
      return 1;
    }

  /* A store which was never added is refused.  */
  swapoff[2] = (char *) other;
  out[0] = 0;
  status = run (swapoff, out, sizeof out);
  if (status != 1)
    {
      printf ("swapoff of %s, which is not a paging store, gave %d and "
	      "said \"%s\"\n", other, status, out);
      failed = 1;
    }

  /* And both are still listed, as before.  */
  out[0] = 0;
  status = run (show, out, sizeof out);
  if (status != 0
      || !listed (out, first, now_line, sizeof now_line)
      || strcmp (now_line, first_line) != 0
      || !listed (out, second, now_line, sizeof now_line)
      || strcmp (now_line, second_line) != 0)
    {
      printf ("after the swapoff of %s, swapon -S says \"%s\"\n",
	      other, out);
      failed = 1;
    }

  /* Taking FIRST away leaves SECOND, with its size.  */
  swapoff[2] = (char *) first;
  out[0] = 0;
  status = run (swapoff, out, sizeof out);
  if (status != 0)
    {
      printf ("swapoff of %s, which does page, gave %d and said \"%s\"\n",
	      first, status, out);
      failed = 1;
    }
  out[0] = 0;
  status = run (show, out, sizeof out);
  if (status != 0
      || listed (out, first, now_line, sizeof now_line)
      || !listed (out, second, now_line, sizeof now_line)
      || strcmp (now_line, second_line) != 0)
    {
      printf ("after the swapoff of %s, swapon -S says \"%s\", and %s was "
	      "\"%s\" before\n", first, out, second, second_line);
      failed = 1;
    }

  /* And then SECOND goes too.  */
  swapoff[2] = (char *) second;
  out[0] = 0;
  status = run (swapoff, out, sizeof out);
  if (status != 0)
    {
      printf ("swapoff of %s, which does page, gave %d and said \"%s\"\n",
	      second, status, out);
      failed = 1;
    }
  out[0] = 0;
  status = run (show, out, sizeof out);
  if (status != 0 || listed (out, second, now_line, sizeof now_line))
    {
      printf ("after the swapoff of %s, swapon -S says \"%s\"\n",
	      second, out);
      failed = 1;
    }

  return failed;
}
