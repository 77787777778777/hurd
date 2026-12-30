/* The exclusive use of a terminal ends when its last user closes it.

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
   along with this program; if not, write to the Free Software
   Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA 02111-1307, USA. */

/* With TIOCEXCL a program can keep a terminal for itself: until it is closed
   or TIOCNXCL is called, nobody else can open it.  That must end when the last
   user has closed the terminal, or the next one has it for themselves without
   having asked for it.  */

#include <errno.h>
#include <error.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

static const char *terminal;
static bool failed;

/* The server of the terminal hears of the last close a moment later, and until
   then the terminal can still be exclusive.  So try for a second.  */
static int
open_terminal (void)
{
  int fd, tries = 0;

  while ((fd = open (terminal, O_RDWR | O_NOCTTY)) < 0)
    {
      if (errno != EBUSY || ++tries > 100)
	error (2, errno, "%s", terminal);
      usleep (10000);
    }
  return fd;
}

static void
control (int fd, unsigned long request, const char *name)
{
  if (ioctl (fd, request) < 0)
    error (2, errno, "%s: %s", terminal, name);
}

/* The terminal is open.  Another open must fail if it is EXCLUSIVE, and work
   if not.  */
static void
check (const char *when, bool exclusive)
{
  int fd = open (terminal, O_RDWR | O_NOCTTY);
  int err = fd < 0 ? errno : 0;
  bool good = err == (exclusive ? EBUSY : 0);

  printf ("%s: %s%s\n", when, err ? strerror (err) : "opened",
	  good ? "" : ": FAILED");
  if (! good)
    failed = true;
  if (fd >= 0)
    close (fd);
}

int
main (void)
{
  int master = posix_openpt (O_RDWR | O_NOCTTY), fd, other;

  if (master < 0 || ! (terminal = ptsname (master)))
    error (2, errno, "no pseudo terminal");
  /* An ordinary user may not be able to become the owner of the terminal, and
     need not be.  */
  grantpt (master);
  unlockpt (master);

  fd = open_terminal ();
  /* A failed run of this program may have left it exclusive.  */
  control (fd, TIOCNXCL, "TIOCNXCL");
  other = open_terminal ();
  control (fd, TIOCEXCL, "TIOCEXCL");
  check ("exclusive", true);
  close (other);
  check ("exclusive, and another user has closed it", true);
  control (fd, TIOCNXCL, "TIOCNXCL");
  check ("no longer exclusive", false);
  control (fd, TIOCEXCL, "TIOCEXCL");
  close (fd);

  fd = open_terminal ();
  check ("opened again after the last user has closed it", false);
  control (fd, TIOCNXCL, "TIOCNXCL");
  return failed;
}
