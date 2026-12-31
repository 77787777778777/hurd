/* The open and close paths of a fifo translator.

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

/* fifoopen SERVER CASE [ROUNDS].  Each case runs SERVER on a node of its own,
   in the current directory.

   short-writer    a writer opens, writes and closes; the reader has the data
   gone-reader     a writer waits; a reader opens without blocking and closes
   last-writer     with --noblock, writers come and go without a reader
   killed-reader   two readers wait, one is killed; the other has the data
   open-reader     a reader has the fifo open, another one waits and is killed;
		   a writer still finds the first  */

#include <errno.h>
#include <error.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static char node[64];
static int rounds;

#define CHECK(cond, ...)						\
  do { if (!(cond)) { printf ("FAIL: " __VA_ARGS__); putchar ('\n');	\
		      exit (1); } } while (0)

static void
ms (int n)
{
  usleep (n * 1000);
}

struct job
{
  int flags, fd, error;
  volatile int done;
};

static void *
open_thread (void *arg)
{
  struct job *j = arg;
  j->fd = open (node, j->flags);
  j->error = errno;
  j->done = 1;
  return NULL;
}

static void
start (struct job *j, int flags)
{
  pthread_t t;
  j->flags = flags;
  j->done = 0;
  CHECK (!pthread_create (&t, NULL, open_thread, j), "pthread_create");
  pthread_detach (t);
}

static int
finished (struct job *j, int limit_ms)
{
  for (; !j->done && limit_ms > 0; limit_ms--)
    ms (1);
  return j->done;
}

static pid_t load[16];
static long loads;

static void
stop_load (void)
{
  for (long i = 0; i < loads; i++)
    kill (load[i], SIGKILL);
}

static void
short_writer (void)
{
  long n = sysconf (_SC_NPROCESSORS_ONLN);

  atexit (stop_load);
  for (; loads < n && loads < 16; loads++)
    if ((load[loads] = fork ()) == 0)
      {
	alarm (100);
	for (;;)
	  ;
      }
  for (int r = 1; r <= rounds; r++)
    {
      struct job reader;
      char c = 0;
      int w;

      start (&reader, O_RDONLY);
      w = open (node, O_WRONLY);
      CHECK (w >= 0, "round %d: open for writing: %s", r, strerror (errno));
      CHECK (write (w, "x", 1) == 1, "round %d: write: %s", r,
	     strerror (errno));
      close (w);
      CHECK (finished (&reader, 5000),
	     "round %d: the reader waits although its writer has been", r);
      CHECK (reader.fd >= 0, "round %d: open for reading: %s", r,
	     strerror (reader.error));
      CHECK (read (reader.fd, &c, 1) == 1 && c == 'x', "round %d: no data", r);
      CHECK (read (reader.fd, &c, 1) == 0, "round %d: no end of file", r);
      close (reader.fd);
      /* The next round must not meet this reader: wait until the server
	 has seen it go.  */
      for (int i = 0; (w = open (node, O_WRONLY | O_NONBLOCK)) >= 0; i++)
	{
	  CHECK (i < 5000, "round %d: the reader stays", r);
	  close (w);
	  ms (1);
	}
    }
}

static void
gone_reader (void)
{
  for (int r = 1; r <= rounds; r++)
    {
      struct job writer;
      int fd;

      start (&writer, O_WRONLY);
      /* On a busy machine the reader may be there before the writer, and
	 then it does not count.  Try again.  */
      for (int i = 0; i < 4 && !writer.done; i++)
	{
	  ms (20);
	  fd = open (node, O_RDONLY | O_NONBLOCK);
	  CHECK (fd >= 0, "round %d: open without blocking: %s", r,
		 strerror (errno));
	  close (fd);
	  finished (&writer, 1000);
	}
      CHECK (writer.done,
	     "round %d: the writer waits although readers have been", r);
      CHECK (writer.fd >= 0, "round %d: open for writing: %s", r,
	     strerror (writer.error));
      ms (500);			/* The reader's close reaches the server.  */
      CHECK (write (writer.fd, "x", 1) == -1 && errno == EPIPE,
	     "round %d: writing without a reader: %s", r, strerror (errno));
      close (writer.fd);
      ms (20);
    }
}

static void
last_writer (void)
{
  for (int r = 1; r <= rounds; r++)
    {
      char buf[8];
      int w, fd;
      ssize_t n;

      w = open (node, O_WRONLY);
      CHECK (w >= 0 && write (w, "a", 1) == 1, "round %d: first writer: %s", r,
	     strerror (errno));
      close (w);
      ms (20);
      w = open (node, O_WRONLY);
      CHECK (w >= 0 && write (w, "b", 1) == 1, "round %d: second writer: %s",
	     r, strerror (errno));
      fd = open (node, O_RDONLY);
      CHECK (fd >= 0, "round %d: reader: %s", r, strerror (errno));
      n = read (fd, buf, sizeof buf);
      CHECK (n == 1 && buf[0] == 'b', "round %d: read %zd bytes: %s", r, n,
	     n < 0 ? strerror (errno) : "not \"b\"");
      close (fd);
      close (w);
      ms (20);
    }
}

/* A process which reads from the fifo up to the end of the file.  Its status
   is 10 and the number of bytes.  */
static pid_t
reader_process (void)
{
  pid_t pid = fork ();

  if (pid == 0)
    {
      int bytes = 0, fd = open (node, O_RDONLY);
      ssize_t n;
      char c;

      CHECK (fd >= 0, "a reader: open: %s", strerror (errno));
      while ((n = read (fd, &c, 1)) > 0)
	bytes++;
      CHECK (n == 0, "a reader: read: %s", strerror (errno));
      exit (10 + bytes);
    }
  CHECK (pid > 0, "fork: %s", strerror (errno));
  return pid;
}

static int
ended (pid_t pid, int *status, int limit_ms)
{
  for (; limit_ms > 0; limit_ms--)
    {
      if (waitpid (pid, status, WNOHANG) == pid)
	return 1;
      ms (1);
    }
  return 0;
}

static void
killed_reader (void)
{
  for (int r = 1; r <= rounds; r++)
    {
      pid_t first, second;
      int status, w;

      first = reader_process ();
      ms (100);
      second = reader_process ();
      ms (100);
      kill (first, SIGTERM);
      CHECK (ended (first, &status, 10000),
	     "round %d: the file system does not pass the signal on", r);
      CHECK (WIFSIGNALED (status), "round %d: the first reader did not wait",
	     r);
      ms (100);
      w = open (node, O_WRONLY);
      CHECK (w >= 0, "round %d: open for writing: %s", r, strerror (errno));
      CHECK (write (w, "x", 1) == 1, "round %d: write: %s", r,
	     strerror (errno));
      close (w);
      CHECK (ended (second, &status, 5000), "round %d: the second reader waits",
	     r);
      CHECK (status == W_EXITCODE (11, 0),
	     "round %d: the second reader has no data, status %#x", r, status);
    }
}

/* The fifo still belongs to the reader which has it open.  */
static void
open_reader (void)
{
  for (int r = 1; r <= rounds; r++)
    {
      struct job writer;
      int reader, status;
      pid_t waiting;
      char c = 0;

      reader = open (node, O_RDONLY | O_NONBLOCK);
      CHECK (reader >= 0, "round %d: open without blocking: %s", r,
	     strerror (errno));
      waiting = reader_process ();
      ms (100);
      kill (waiting, SIGTERM);
      CHECK (ended (waiting, &status, 10000),
	     "round %d: the file system does not pass the signal on", r);
      CHECK (WIFSIGNALED (status), "round %d: the second reader did not wait",
	     r);
      ms (100);
      start (&writer, O_WRONLY);
      CHECK (finished (&writer, 5000),
	     "round %d: the writer waits although a reader is there", r);
      CHECK (writer.fd >= 0, "round %d: open for writing: %s", r,
	     strerror (writer.error));
      CHECK (write (writer.fd, "x", 1) == 1, "round %d: write: %s", r,
	     strerror (errno));
      CHECK (read (reader, &c, 1) == 1 && c == 'x', "round %d: no data", r);
      close (writer.fd);
      close (reader);
      ms (20);
    }
}

static int
settrans (const char *server, const char *option, int go_away)
{
  int status = -1;
  pid_t pid = fork ();
  if (pid == 0)
    {
      if (go_away)
	execlp ("settrans", "settrans", "-agf", node, NULL);
      else
	execlp ("settrans", "settrans", "-ac", node, server, option, NULL);
      _exit (127);
    }
  waitpid (pid, &status, 0);
  return status;
}

static const struct
{
  const char *name, *option;
  void (*run) (void);
  int rounds;
} cases[] =
  {
    { "short-writer", NULL, short_writer, 200 },
    { "gone-reader", NULL, gone_reader, 5 },
    { "last-writer", "--noblock", last_writer, 10 },
    { "killed-reader", NULL, killed_reader, 5 },
    { "open-reader", NULL, open_reader, 5 },
  };

int
main (int argc, char **argv)
{
  size_t i;
  int status;
  pid_t pid;

  if (argc < 3)
    error (2, 0, "usage: fifoopen SERVER CASE [ROUNDS]");
  for (i = 0; i < sizeof cases / sizeof cases[0]; i++)
    if (!strcmp (argv[2], cases[i].name))
      break;
  if (i == sizeof cases / sizeof cases[0])
    error (2, 0, "%s: no such case", argv[2]);
  rounds = argc > 3 ? atoi (argv[3]) : cases[i].rounds;

  setvbuf (stdout, NULL, _IOLBF, 0);
  signal (SIGPIPE, SIG_IGN);
  snprintf (node, sizeof node, "fifoopen-%d", (int) getpid ());
  if (settrans (argv[1], cases[i].option, 0))
    error (2, 0, "settrans %s failed", argv[1]);

  pid = fork ();
  if (pid == 0)
    {
      alarm (90);
      cases[i].run ();
      exit (0);
    }
  waitpid (pid, &status, 0);
  if (WIFSIGNALED (status))
    printf ("FAIL: signal %d%s\n", WTERMSIG (status),
	    WTERMSIG (status) == SIGALRM ? " (time limit)" : "");
  status = !WIFEXITED (status) || WEXITSTATUS (status);
  printf ("%s %s\n", status ? "failed" : "ok", cases[i].name);
  settrans (argv[1], NULL, 1);
  return status;
}
