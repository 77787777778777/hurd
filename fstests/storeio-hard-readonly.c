/* storeio: A node over a file which cannot be written refuses writing.

   Copyright (C) 2026 Free Software Foundation, Inc.

   This program is free software; you can redistribute it and/or
   modify it under the terms of the GNU General Public License as
   published by the Free Software Foundation; either version 2, or (at
   your option) any later version.

   This program is distributed in the hope that it will be useful, but
   WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
   General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with this program; if not, write to the Free Software
   Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.  */

/* storeio-hard-readonly [STOREIO]: STOREIO is the storeio translator (default
   /hurd/storeio).

   An ordinary user starts STOREIO -T file on a file of root's with
   mode 644.  An open of the node for writing must say EROFS; an open for
   reading works, before and after, and reads the right bytes of two
   blocks.  A file which the user may write is still written through a
   node and comes out so in the file.

   Every step has a time limit of its own.  Exit status 1 on failure, 0 if
   all went well.  */

#include <errno.h>
#include <error.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define LIMIT 10		/* seconds one step may take */
#define BLOCKS 1024		/* two blocks of the file store (512 bytes) */
#define USER 1000		/* the ordinary user */

static const char *storeio = "/hurd/storeio";
static char dir[] = "/tmp/storeio-ro-XXXXXX";
static char ro[sizeof dir + 8];
static char rw[sizeof dir + 8];
static char node1[sizeof dir + 8];
static char node2[sizeof dir + 8];
static char content[BLOCKS];
static char written[BLOCKS];

/* Make the bytes of the read-only file and of what is written to the
   writable one.  */
static void
fill (void)
{
  int i;

  for (i = 0; i < BLOCKS; i++)
    {
      content[i] = (i < BLOCKS / 2) ? '0' + i % 10 : 'A' + i % 26;
      written[i] = 'a' + i % 26;
    }
}

/* Run ARGV and wait for it.  Returns 0 if it ended with status 0.  */
static int
run (char *const argv[])
{
  pid_t pid = fork ();
  int status;

  if (pid < 0)
    error (2, errno, "fork");
  if (pid == 0)
    {
      execvp (argv[0], argv);
      _exit (127);
    }
  if (waitpid (pid, &status, 0) != pid)
    error (2, errno, "waitpid");
  return !WIFEXITED (status) || WEXITSTATUS (status) != 0;
}

/* Start storeio on NODE over FILE, as the user.  */
static int
start_storeio (const char *node, const char *file)
{
  char *argv[] = { "settrans", "-a", (char *) node,
		   (char *) storeio, "-T", "file", (char *) file, NULL };

  if (run (argv))
    {
      printf ("starting storeio on %s: FAILED\n", file);
      return -1;
    }
  return 0;
}

static int
read_blocks (int fd, const char *what)
{
  char buf[BLOCKS];
  size_t done = 0;

  while (done < sizeof buf)
    {
      ssize_t n = read (fd, buf + done, sizeof buf - done);
      if (n <= 0)
	{
	  printf ("%s: read after %zu bytes: %s\n", what, done,
		  n < 0 ? strerror (errno) : "nothing");
	  return -1;
	}
      done += n;
    }
  if (memcmp (buf, content, sizeof buf) != 0)
    {
      printf ("%s: wrong bytes\n", what);
      return -1;
    }
  return 0;
}

/* The steps, each in a child of its own with LIMIT seconds.  Return 0
   when all is as it should be.  */

static int
step_read_open (void)
{
  int fd = open (node1, O_RDONLY);

  if (fd < 0)
    {
      printf ("open for reading: %s\n", strerror (errno));
      return 1;
    }
  close (fd);
  return 0;
}

static int
step_write_open (void)
{
  char c = 'x';
  int fd = open (node1, O_WRONLY);

  if (fd < 0)
    {
      if (errno == EROFS)
	return 0;
      printf ("open for writing: %s\n", strerror (errno));
      return 1;
    }

  /* The red case: it opens, and a write of one byte goes into the
     buffer.  */
  {
    ssize_t n = write (fd, &c, 1);
    printf ("open for writing: succeeded; write of one byte: %s\n",
	    n == 1 ? "succeeded" : strerror (errno));
  }
  close (fd);
  return 1;
}

static int
step_read_blocks (void)
{
  int fd = open (node1, O_RDONLY);

  if (fd < 0)
    {
      printf ("open for reading: %s\n", strerror (errno));
      return 1;
    }
  if (read_blocks (fd, "two blocks") < 0)
    {
      close (fd);
      return 1;
    }
  close (fd);
  return 0;
}

static int
step_read_again (void)
{
  int fd = open (node1, O_RDONLY);

  if (fd < 0)
    {
      printf ("open for reading again: %s\n", strerror (errno));
      return 1;
    }
  close (fd);
  return 0;
}

static int
step_write_rw (void)
{
  char *gargv[] = { "settrans", "-g", (char *) node2, NULL };
  char buf[BLOCKS];
  size_t done = 0;
  int fd;

  if (start_storeio (node2, rw) < 0)
    return 1;

  fd = open (node2, O_WRONLY);
  if (fd < 0)
    {
      printf ("open the writable node for writing: %s\n", strerror (errno));
      return 1;
    }
  while (done < sizeof written)
    {
      ssize_t n = write (fd, written + done, sizeof written - done);
      if (n <= 0)
	{
	  printf ("write to the writable node: %s\n", strerror (errno));
	  close (fd);
	  return 1;
	}
      done += n;
    }
  close (fd);

  /* Let the translator go away, so that what it holds is written.  */
  if (run (gargv))
    {
      printf ("the translator on %s did not go away\n", node2);
      return 1;
    }

  fd = open (rw, O_RDONLY);
  if (fd < 0)
    {
      printf ("open %s: %s\n", rw, strerror (errno));
      return 1;
    }
  done = 0;
  while (done < sizeof buf)
    {
      ssize_t n = read (fd, buf + done, sizeof buf - done);
      if (n <= 0)
	{
	  printf ("read %s after %zu bytes: %s\n", rw, done, strerror (errno));
	  close (fd);
	  return 1;
	}
      done += n;
    }
  close (fd);
  if (memcmp (buf, written, sizeof buf) != 0)
    {
      printf ("the writable file: wrong bytes\n");
      return 1;
    }
  return 0;
}

/* Run FN in a child with LIMIT seconds.  */
static int
step (const char *name, int (*fn) (void))
{
  pid_t pid = fork ();
  int status;
  int i;

  if (pid < 0)
    error (2, errno, "fork");
  if (pid == 0)
    _exit (fn ());

  for (i = 0; i < LIMIT * 10; i++)
    {
      pid_t r = waitpid (pid, &status, WNOHANG);
      if (r == pid)
	{
	  if (WIFEXITED (status) && WEXITSTATUS (status) == 0)
	    {
	      printf ("%s: ok\n", name);
	      return 0;
	    }
	  printf ("%s: FAILED\n", name);
	  return 1;
	}
      usleep (100000);
    }
  kill (pid, SIGKILL);
  waitpid (pid, &status, 0);
  printf ("%s: no answer in %d s\n", name, LIMIT);
  return 1;
}

/* All the steps, as the ordinary user.  */
static int
as_user (void)
{
  if (setgid (USER) != 0 || setuid (USER) != 0)
    {
      printf ("setuid %d: %s\n", USER, strerror (errno));
      return 1;
    }

  if (start_storeio (node1, ro) < 0)
    return 1;

  /* The first open makes storeio open its store, and the later ones find it
     open.  */
  return step ("the first open, for writing, is refused", step_write_open)
    | step ("open for reading", step_read_open)
    | step ("read two blocks", step_read_blocks)
    | step ("open for writing is refused", step_write_open)
    | step ("open for reading again", step_read_again)
    | step ("a writable file through a node", step_write_rw);
}

int
main (int argc, char *argv[])
{
  int status;
  pid_t pid;
  int fd;
  int bad;

  if (argc > 1)
    storeio = argv[1];

  setvbuf (stdout, NULL, _IONBF, 0);
  fill ();

  if (mkdtemp (dir) == NULL)
    error (2, errno, "mkdtemp");
  if (chmod (dir, 0777) != 0)
    error (2, errno, "chmod %s", dir);

  snprintf (ro, sizeof ro, "%s/ro", dir);
  snprintf (rw, sizeof rw, "%s/rw", dir);
  snprintf (node1, sizeof node1, "%s/a", dir);
  snprintf (node2, sizeof node2, "%s/b", dir);

  fd = open (ro, O_CREAT | O_WRONLY, 0644);
  if (fd < 0)
    error (2, errno, "open %s", ro);
  if (write (fd, content, sizeof content) != sizeof content)
    error (2, errno, "write %s", ro);
  close (fd);
  if (chmod (ro, 0644) != 0)
    error (2, errno, "chmod %s", ro);

  /* A store is as large as its file.  */
  fd = open (rw, O_CREAT | O_WRONLY, 0666);
  if (fd < 0)
    error (2, errno, "open %s", rw);
  if (write (fd, content, sizeof content) != sizeof content)
    error (2, errno, "write %s", rw);
  close (fd);
  if (chmod (rw, 0666) != 0)
    error (2, errno, "chmod %s", rw);

  /* The nodes the user will set translators on.  */
  fd = open (node1, O_CREAT | O_WRONLY, 0666);
  if (fd < 0)
    error (2, errno, "open %s", node1);
  close (fd);
  if (chown (node1, USER, USER) != 0)
    error (2, errno, "chown %s", node1);
  fd = open (node2, O_CREAT | O_WRONLY, 0666);
  if (fd < 0)
    error (2, errno, "open %s", node2);
  close (fd);
  if (chown (node2, USER, USER) != 0)
    error (2, errno, "chown %s", node2);

  pid = fork ();
  if (pid < 0)
    error (2, errno, "fork");
  if (pid == 0)
    _exit (as_user ());
  if (waitpid (pid, &status, 0) != pid)
    error (2, errno, "waitpid");
  bad = !WIFEXITED (status) || WEXITSTATUS (status) != 0;

  /* Take the translator off the node and remove what is left.  */
  {
    char *gargv[] = { "settrans", "-g", (char *) node1, NULL };
    run (gargv);
  }
  unlink (node1);
  unlink (node2);
  unlink (ro);
  unlink (rw);
  rmdir (dir);

  return bad;
}
