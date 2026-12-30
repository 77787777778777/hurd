/* An ordinary user can make a pseudo terminal without help from root.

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

/* The slave of a pseudo terminal belongs to the user who opens the master, so
   grantpt has nothing left to do that needs root.  Nobody else can open the
   slave.  When the master is closed, the terminal goes back to its former
   owner, and the next user can take it.

   Run by root, this does everything as two ordinary users, one after the
   other.  Run by an ordinary user, it does only the first part.  */

#include <errno.h>
#include <error.h>
#include <fcntl.h>
#include <grp.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

static bool failed;

static void
fail (const char *what, const char *name)
{
  printf ("%s: %s: FAILED\n", name, what);
  failed = true;
}

static void
become (uid_t uid)
{
  if (uid != getuid ()
      && (setgroups (0, NULL) < 0 || setgid (uid) < 0 || setuid (uid) < 0))
    error (2, errno, "cannot become user %u", (unsigned int) uid);
}

/* Whether what is written to FROM comes out at TO.  */
static bool
passes (int from, int to)
{
  char line[16];
  ssize_t n;

  if (write (from, "hello\n", 6) != 6)
    return false;
  n = read (to, line, sizeof line);
  return n >= 6 && memcmp (line, "hello", 5) == 0;
}

/* The slave NAME must belong to UID, and other users must not get at it.  */
static void
check_owner (const char *name, uid_t uid, const char *when)
{
  struct stat st;

  if (stat (name, &st) < 0)
    fail (strerror (errno), name);
  else if (st.st_uid != uid || (st.st_mode & 0607) != 0600)
    {
      printf ("%s: user %u, mode %03o %s\n", name, (unsigned int) st.st_uid,
	      (unsigned int) st.st_mode & 0777, when);
      fail ("wrong owner or mode", name);
    }
}

/* Make a pseudo terminal as the user UID, use it, write its name to the pipe
   OUT and keep it until the pipe IN is closed.  */
static void
use_terminal (uid_t uid, int out, int in)
{
  int master, slave;
  struct termios state;
  char *name, c;

  become (uid);
  master = posix_openpt (O_RDWR | O_NOCTTY);
  if (master < 0 || ! (name = ptsname (master)))
    error (2, errno, "no pseudo terminal");

  check_owner (name, uid, "before grantpt");
  if (grantpt (master) < 0)
    fail (strerror (errno), "grantpt");
  if (unlockpt (master) < 0)
    fail (strerror (errno), "unlockpt");
  check_owner (name, uid, "after grantpt");

  slave = open (name, O_RDWR | O_NOCTTY);
  if (slave < 0)
    fail (strerror (errno), name);
  else
    {
      /* Without echo each line comes out on the other side only.  */
      if (tcgetattr (slave, &state) == 0)
	{
	  state.c_lflag &= ~ECHO;
	  tcsetattr (slave, TCSANOW, &state);
	}
      if (! passes (master, slave) || ! passes (slave, master))
	fail ("a line does not come through", name);
    }

  if (write (out, name, strlen (name) + 1) < 0)
    error (2, errno, "pipe");
  close (out);
  while (read (in, &c, 1) < 0 && errno == EINTR)
    ;
  exit (failed);
}

/* Return the exit status of PID.  */
static int
result (pid_t pid)
{
  int status;

  while (waitpid (pid, &status, 0) < 0)
    if (errno != EINTR)
      error (2, errno, "waitpid");
  return WIFEXITED (status) ? WEXITSTATUS (status) : 1;
}

/* Let UID have a pseudo terminal, and OTHER try to open its slave.  */
static void
test (uid_t uid, uid_t other)
{
  int out[2], in[2], tries, status;
  char name[64] = "";
  struct stat st;
  pid_t pid;

  if (pipe (out) < 0 || pipe (in) < 0)
    error (2, errno, "pipe");
  fflush (stdout);
  pid = fork ();
  if (pid < 0)
    error (2, errno, "fork");
  if (pid == 0)
    {
      close (out[0]);
      close (in[1]);
      use_terminal (uid, out[1], in[0]);
    }
  close (out[1]);
  close (in[0]);

  if (read (out[0], name, sizeof name - 1) > 0 && other != uid)
    {
      pid_t second = fork ();

      if (second == 0)
	{
	  become (other);
	  if (open (name, O_RDWR | O_NOCTTY | O_NONBLOCK) >= 0
	      || errno != EACCES)
	    fail ("another user can open it", name);
	  exit (failed);
	}
      if (second < 0 || result (second) != 0)
	failed = true;
    }
  close (out[0]);
  close (in[1]);
  status = result (pid);
  if (status > 1)
    exit (status);
  if (status != 0)
    failed = true;

  /* The server of the terminal hears of the end a moment later.  */
  for (tries = 0; *name && stat (name, &st) == 0 && st.st_uid == uid
		  && getuid () == 0; tries++)
    {
      if (tries == 100)
	{
	  fail ("it still belongs to its last user", name);
	  break;
	}
      usleep (10000);
    }
  printf ("user %u: %s: done\n", (unsigned int) uid, name);
}

int
main (void)
{
  if (getuid () != 0)
    test (getuid (), getuid ());
  else
    {
      test (65533, 65534);
      test (65534, 65533);
    }
  return failed;
}
