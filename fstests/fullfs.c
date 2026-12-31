/* Test what happens when files are made in a full file system.
   Copyright (C) 2026 Free Software Foundation, Inc.

   This file is part of the GNU Hurd.

   The GNU Hurd is free software; you can redistribute it and/or
   modify it under the terms of the GNU General Public License as
   published by the Free Software Foundation; either version 2, or (at
   your option) any later version.

   The GNU Hurd is distributed in the hope that it will be useful, but
   WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
   General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with this program; see the file COPYING.  If not, write to the Free
   Software Foundation, 675 Mass Ave, Cambridge, MA 02139, USA.  */

/* fullfs DIRECTORY.  Fill the file system of DIRECTORY with one large file,
   and make small ones until there is no room for them either.  All that is
   there already must stay.  Use a small file system of its own for this:

     settrans -ac /tmp/m /hurd/tmpfs 2M
     fullfs /tmp/m

   Exit status 1 if something failed, 2 if the test could not begin.  */

#include <errno.h>
#include <error.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int
make_file (const char *name)
{
  int fd = open (name, O_WRONLY | O_CREAT | O_EXCL, 0600);

  return fd < 0 ? -1 : close (fd);
}

static int
make_directory (const char *name)
{
  return mkdir (name, 0700);
}

static int
make_link (const char *name)
{
  return symlink ("nowhere", name);
}

static const struct
{
  const char *name;
  int (*make) (const char *);
  int (*clear) (const char *);
} kinds[] =
{
  { "file", make_file, unlink },
  { "directory", make_directory, rmdir },
  { "link", make_link, unlink },
};

/* Make so many of this kind until it fails, and then remove them.  */
static int
fill (int kind)
{
  char name[32], old[4] = "";
  int fd, i, count, err, failed;

  /* There can be room for any number of them.  */
  for (count = 0; count < 1000; count++)
    {
      sprintf (name, "%s%d", kinds[kind].name, count);
      errno = 0;
      if (kinds[kind].make (name) < 0)
	break;
    }
  err = errno;

  fd = open ("old", O_RDONLY);
  failed = ((err && err != ENOSPC)
	    || read (fd, old, 3) != 3 || strcmp (old, "old"));
  close (fd);
  for (i = 0; i < count; i++)
    {
      sprintf (name, "%s%d", kinds[kind].name, i);
      failed |= kinds[kind].clear (name) < 0;
    }
  if (failed)
    printf ("%s: after %d more: %s: WRONG\n", kinds[kind].name, count,
	    strerror (err));
  else
    printf ("%s: right\n", kinds[kind].name);
  return failed;
}

int
main (int argc, char **argv)
{
  static char buf[4096];
  int fd, kind, failed = 0;

  if (argc != 2)
    error (2, 0, "usage: fullfs DIRECTORY");
#ifdef SIGLOST
  /* The file system may go away.  Then the calls fail.  */
  signal (SIGLOST, SIG_IGN);
#endif
  setvbuf (stdout, NULL, _IOLBF, 0);
  if (chdir (argv[1]) < 0)
    error (2, errno, "%s", argv[1]);

  fd = open ("old", O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd < 0 || write (fd, "old", 3) != 3 || close (fd) < 0)
    error (2, errno, "old");
  fd = open ("large", O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd < 0)
    error (2, errno, "large");
  while (write (fd, buf, sizeof buf) > 0)
    ;
  if (errno != ENOSPC)
    error (2, errno, "large");
  close (fd);

  for (kind = 0; kind < 3; kind++)
    failed |= fill (kind);
  unlink ("large");
  unlink ("old");
  return failed;
}
