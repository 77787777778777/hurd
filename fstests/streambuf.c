/* Writes to a streamio node.

   Copyright (C) 2026 Free Software Foundation, Inc.

   This file is part of the GNU Hurd.

   The GNU Hurd is free software; you can redistribute it and/or modify
   it under the terms of the GNU General Public License as published by
   the Free Software Foundation; either version 2, or (at your option)
   any later version.

   The GNU Hurd is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with the GNU Hurd; see the file COPYING.  If not, write to
   the Free Software Foundation, 675 Mass Ave, Cambridge, MA 02139, USA.  */

/* streambuf [STREAMIO [DEVICE]]: STREAMIO is the streamio translator
   (default /hurd/streamio), DEVICE the device it serves (default
   console).

   The translator buffers 256 bytes of output.  A write of 256 bytes fills
   the buffer and the translator takes 128 of them out to send to the
   device; a write of 128 bytes after it is placed at the end of the
   array, over the condition variable malloc put after it.  The translator
   then waits for that word to change and the write never ends.  Both
   writes must come back.

   Second, 600 bytes written to the node, which stays open: all of it must
   have left the translator within LIMIT seconds.  Then the 256 byte
   output buffer is empty again, and a write of 256 bytes without waiting
   is taken whole.

   Third, several processes open the node, write to it and close it at the
   same time.  The last user closes the device; that must not happen under a
   new user, or the translator crashes.

   Exit status 1 on failure, 0 if all went well.  */

#include <errno.h>
#include <error.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define LIMIT 10		/* seconds one write may take */
#define PIECES 384		/* 256 to fill the buffer, then 128 */

static char dir[] = "/tmp/streambuf-XXXXXX";
static char node[sizeof dir + 16];
static char pidfile[sizeof dir + 16];
static const char *streamio = "/hurd/streamio";
static const char *device = "console";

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

/* In a child: write 256 bytes to the node, filling the translator's
   buffer, and then 128 more.  Returns 0 when both writes came back.  */
static unsigned char
write_pieces (void *arg)
{
  static char buf[PIECES];
  const char *node = arg;
  ssize_t n;
  int fd;
  size_t i;

  for (i = 0; i < sizeof buf; i++)
    buf[i] = "abcdefgh"[i % 8];

  fd = open (node, O_WRONLY);
  if (fd < 0)
    {
      printf ("open %s: %s\n", node, strerror (errno));
      return 1;
    }

  n = write (fd, buf, 256);
  if (n != 256)
    {
      printf ("write of 256 bytes: %zd, %s\n", n,
	      n < 0 ? strerror (errno) : "short write");
      return 2;
    }

  n = write (fd, buf + 256, 128);
  if (n != 128)
    {
      printf ("write of 128 bytes after a full buffer: %zd, %s\n", n,
	      n < 0 ? strerror (errno) : "short write");
      return 3;
    }

  return 0;
}

/* In a child: write 600 bytes to the node, which stays open.  All of it
   must have left the translator within LIMIT seconds; then a write of 256
   bytes without waiting is taken whole, for the output buffer of 256
   bytes is empty again.  Until it is, such a write takes only what there
   is room for: what is taken is counted and the rest is written again.
   Returns 0 when all 256 were taken.  */
static unsigned char
write_600 (void *arg)
{
  static char buf[600 + 256];
  const char *node = arg;
  ssize_t n;
  int fd;
  size_t i;
  size_t done;
  time_t end;

  for (i = 0; i < sizeof buf; i++)
    buf[i] = "abcdefgh"[i % 8];

  fd = open (node, O_WRONLY);
  if (fd < 0)
    {
      printf ("open %s: %s\n", node, strerror (errno));
      return 1;
    }

  /* A write to a translator may take a part only: go on until all 600
     are taken.  */
  for (done = 0; done < 600; )
    {
      n = write (fd, buf + done, 600 - done);
      if (n <= 0)
	{
	  printf ("write of 600 bytes: %zd after %zu, %s\n", n, done,
		  n < 0 ? strerror (errno) : "nothing written");
	  return 2;
	}
      done += n;
    }

  if (fcntl (fd, F_SETFL, O_NONBLOCK) < 0)
    {
      printf ("fcntl: %s\n", strerror (errno));
      return 3;
    }

  end = time (NULL) + LIMIT;
  for (done = 0; done < 256; )
    {
      n = write (fd, buf + 600 + done, 256 - done);
      if (n > 0)
	{
	  done += n;
	  continue;
	}
      if (n < 0 && errno != EWOULDBLOCK && errno != EAGAIN)
	{
	  printf ("write of 256 bytes without waiting: %s\n",
		  strerror (errno));
	  return 4;
	}
      if (time (NULL) >= end)
	{
	  printf ("%d s after the write of 600 bytes, a write of 256 bytes"
		  " without waiting: %zu of 256 taken: FAILED\n", LIMIT, done);
	  return 5;
	}
      usleep (20000);
    }

  return 0;
}

/* Several processes open the node, write 256 bytes and close it, again
   and again, at the same time.  Every round must write all 256 bytes
   (in one piece or more) and close without an error, and the translator
   must still be the same one at the end: when the last user goes, its
   close must not close the device under a new user, or the translator
   crashes.  */

#define WRITERS 4
#define ROUNDS 100

/* In a child: ROUNDS times open the node, write 256 bytes and close it.
   A write may come back in pieces, the buffer of the translator being
   256 bytes and shared; the rest is written again.  Exits 0 when all
   rounds wrote all 256 bytes and closed.  */
static void
writer (void)
{
  char buf[256];
  size_t i;
  int r;

  for (i = 0; i < sizeof buf; i++)
    buf[i] = "abcdefgh"[i % 8];

  /* A server that does not answer any more must not stop the test.  */
  alarm (30 * LIMIT);

  for (r = 0; r < ROUNDS; r++)
    {
      size_t done = 0;
      int fd = open (node, O_WRONLY);

      if (fd < 0)
	_exit (1);
      while (done < sizeof buf)
	{
	  ssize_t n = write (fd, buf + done, sizeof buf - done);
	  if (n <= 0)
	    _exit (2);
	  done += n;
	}
      if (close (fd) != 0)
	_exit (3);
    }
  _exit (0);
}

/* Run FUN in a child and wait for its answer, at most SECONDS.  Returns
   the byte the child gave, -1 when it did not answer in time, -2 when it
   died before it answered.  */
static int
in_time_limit (unsigned char (*fun) (void *), void *arg, int seconds)
{
  int p[2], n, status;
  pid_t pid;
  struct pollfd pfd;
  unsigned char c;

  if (pipe (p) < 0)
    error (2, errno, "pipe");
  pid = fork ();
  if (pid < 0)
    error (2, errno, "fork");
  if (pid == 0)
    {
      setvbuf (stdout, NULL, _IONBF, 0);
      close (p[0]);
      c = fun (arg);
      write (p[1], &c, 1);
      _exit (0);
    }
  close (p[1]);
  pfd.fd = p[0];
  pfd.events = POLLIN;
  n = poll (&pfd, 1, seconds * 1000);
  if (n <= 0)
    {
      kill (pid, SIGKILL);
      waitpid (pid, &status, 0);
      close (p[0]);
      return -1;
    }
  n = read (p[0], &c, 1);
  close (p[0]);
  waitpid (pid, &status, 0);
  if (n != 1)
    {
      if (WIFSIGNALED (status))
	printf ("the child died of signal %d (%s)\n",
		WTERMSIG (status), strsignal (WTERMSIG (status)));
      else
	printf ("the child ended with status %d and gave no answer\n",
		WIFEXITED (status) ? WEXITSTATUS (status) : 0);
      return -2;
    }
  return c;
}

/* Take the translator off the node with settrans -fga, in a child which
   gets five seconds and is then killed: a server which holds its lock, as
   in the red case, does not answer.  Returns whether it went away.  */
static int
detach (void)
{
  char *argv[4];
  pid_t pid;
  int status;
  int i;

  argv[0] = "settrans";
  argv[1] = "-fga";
  argv[2] = node;
  argv[3] = NULL;

  pid = fork ();
  if (pid < 0)
    error (2, errno, "fork");
  if (pid == 0)
    {
      execvp (argv[0], argv);
      _exit (127);
    }

  for (i = 0; i < 5; ++i)
    {
      pid_t r = waitpid (pid, &status, WNOHANG);
      if (r == pid)
	return WIFEXITED (status) && WEXITSTATUS (status) == 0;
      sleep (1);
    }
  kill (pid, SIGKILL);
  waitpid (pid, &status, 0);
  return 0;
}

/* Take the translator off and remove the node and the directory.  A
   server which holds its lock, as in the red case, does not go away; the
   node is then left where it is, for unlinking it would wait for that
   server.  */
static void
clean_up (void)
{
  if (!detach ())
    {
      printf ("the translator on %s did not go away; the node stays\n",
	      node);
      return;
    }
  unlink (node);
  unlink (pidfile);
  rmdir (dir);
}

int
main (int argc, char *argv[])
{
  char *start[8];
  int r;
  int fd;

  if (argc > 3)
    error (2, 0, "usage: %s [STREAMIO [DEVICE]]", argv[0]);
  if (argc > 1)
    streamio = argv[1];
  if (argc > 2)
    device = argv[2];

  if (mkdtemp (dir) == NULL)
    error (2, errno, "mkdtemp");
  snprintf (node, sizeof node, "%s/node", dir);
  snprintf (pidfile, sizeof pidfile, "%s/pid", dir);

  fd = open (node, O_CREAT | O_RDWR, 0600);
  if (fd < 0)
    error (2, errno, "open %s", node);
  close (fd);

  start[0] = "settrans";
  start[1] = "-a";
  start[2] = "-F";
  start[3] = pidfile;
  start[4] = node;
  start[5] = (char *) streamio;
  start[6] = (char *) device;
  start[7] = NULL;
  if (run (start))
    {
      printf ("starting %s on %s: FAILED\n", streamio, device);
      return 1;
    }

  r = in_time_limit (write_pieces, node, LIMIT);
  if (r < 0)
    {
      if (r == -1)
	printf ("write of 128 bytes after a full buffer: no answer in %d s\n",
		LIMIT);
      else
	printf ("write of 128 bytes after a full buffer: the child died\n");
      clean_up ();
      return 1;
    }
  if (r != 0)
    {
      clean_up ();
      return 1;
    }

  printf ("write of 128 bytes after a full buffer: ok\n");

  r = in_time_limit (write_600, node, LIMIT + 20);
  if (r < 0)
    {
      if (r == -1)
	printf ("write of 600 bytes, then a write of 256 bytes without"
		" waiting: no answer in %d s\n", LIMIT + 20);
      else
	printf ("write of 600 bytes, then a write of 256 bytes without"
		" waiting: the child died\n");
      clean_up ();
      return 1;
    }
  if (r != 0)
    {
      clean_up ();
      return 1;
    }

  printf ("write of 600 bytes, then a write of 256 bytes without waiting:"
	  " ok\n");

  /* Several processes open, write and close the node at the same time.  */
  {
    FILE *f;
    long tpid;
    pid_t kids[WRITERS];
    int i, bad = 0;

    f = fopen (pidfile, "r");
    if (f == NULL)
      error (2, errno, "open %s", pidfile);
    if (fscanf (f, "%ld", &tpid) != 1)
      error (2, 0, "%s: no pid in it", pidfile);
    fclose (f);

    for (i = 0; i < WRITERS; i++)
      {
	kids[i] = fork ();
	if (kids[i] < 0)
	  error (2, errno, "fork");
	if (kids[i] == 0)
	  writer ();
      }
    for (i = 0; i < WRITERS; i++)
      {
	int status;
	waitpid (kids[i], &status, 0);
	if (!WIFEXITED (status) || WEXITSTATUS (status) != 0)
	  {
	    bad = 1;
	    printf ("writer %d: %s %d\n", i,
		    WIFEXITED (status) ? "exit status" : "signal",
		    WIFEXITED (status) ? WEXITSTATUS (status)
		    : WTERMSIG (status));
	  }
      }
    if (bad || kill (tpid, 0) != 0)
      {
	printf ("%d processes, %d rounds of open, write 256 bytes and close:"
		" FAILED%s\n", WRITERS, ROUNDS,
		bad ? "" : " (the translator is gone)");
	clean_up ();
	return 1;
      }
    printf ("%d processes, %d rounds of open, write 256 bytes and close:"
	    " ok; the translator %ld is still the same one\n",
	    WRITERS, ROUNDS, tpid);
  }

  clean_up ();
  return 0;
}
