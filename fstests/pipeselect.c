/* Waiting on a local socket for reading and writing at once.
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

/* pipeselect [SERVER [CASE]].  The faults looked for here can end the server
   of local sockets, and with it every pipe of the system, so give it one of
   its own:

     settrans -ac /tmp/pf /hurd/pflocal
     pipeselect /tmp/pf

   Exit status 1 if a case failed.  */

#include <errno.h>
#include <error.h>
#include <fcntl.h>
#include <hurd.h>
#include <hurd/socket.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static socket_t server;

static double
now (void)
{
  struct timespec t;

  clock_gettime (CLOCK_MONOTONIC, &t);
  return t.tv_sec + t.tv_nsec / 1e9;
}

static void
fail (const char *what)
{
  printf ("%s: %s", what, strerror (errno));
  fflush (stdout);
  _exit (1);
}

static int
new_socket (socket_t *port)
{
  error_t err;

  if (server == MACH_PORT_NULL)
    return socket (AF_UNIX, SOCK_STREAM, 0);
  err = socket_create (server, SOCK_STREAM, 0, port);
  if (err)
    {
      errno = err;
      return -1;
    }
  return openport (*port, O_RDWR);
}

static void
new_pair (int sv[2])
{
  socket_t port[2];

  if (server == MACH_PORT_NULL)
    {
      if (socketpair (AF_UNIX, SOCK_STREAM, 0, sv) < 0)
	fail ("socketpair");
      return;
    }
  sv[0] = new_socket (&port[0]);
  sv[1] = new_socket (&port[1]);
  if (sv[0] < 0 || sv[1] < 0)
    fail ("socket");
  errno = socket_connect2 (port[0], port[1]);
  if (errno)
    fail ("connect2");
}

/* A pair of which SV[0] can neither be read nor written.  */
static void
full_pair (int sv[2])
{
  static char block[4096];
  struct pollfd p;

  new_pair (sv);
  p.fd = sv[0];
  p.events = POLLIN | POLLOUT;
  fcntl (sv[0], F_SETFL, O_NONBLOCK);
  while (write (sv[0], block, sizeof block) > 0)
    ;
  if (poll (&p, 1, 0) != 0)
    fail ("the socket does not get full");
}

/* Many wait for the same socket: a byte which arrives is news for all.  */
static int
all_told (void)
{
  enum { N = 4 };
  int sv[2], answers[2], i, told = 0;
  char c;

  full_pair (sv);
  new_pair (answers);
  for (i = 0; i < N; i++)
    if (fork () == 0)
      {
	struct pollfd p = { sv[0], POLLIN | POLLOUT, 0 };

	c = poll (&p, 1, 4000) == 1;
	_exit (write (answers[1], &c, 1) != 1);
      }
  sleep (1);
  if (write (sv[1], "x", 1) != 1)
    fail ("write");
  for (i = 0; i < N && read (answers[0], &c, 1) == 1; i++)
    told += c;
  printf ("%d of %d were told", told, N);
  return told == N;
}

/* The byte arrives at any moment, also when the other is about to wait.  */
static int
none_lost (void)
{
  int sv[2], answers[2], rounds = 0, lost = 0;
  double end;
  char c;

  full_pair (sv);
  new_pair (answers);
  if (fork () == 0)
    for (;;)
      {
	struct pollfd p = { sv[0], POLLIN | POLLOUT, 0 };

	c = poll (&p, 1, 500) == 0;
	while (read (sv[0], &(char) { 0 }, 1) != 1)
	  if (errno != EAGAIN)
	    _exit (1);
	  else
	    poll (&p, 1, 10);
	if (write (answers[1], &c, 1) != 1)
	  _exit (1);
      }
  for (end = now () + 8; now () < end; rounds++)
    {
      if (write (sv[1], "x", 1) != 1 || read (answers[0], &c, 1) != 1)
	fail ("round trip");
      lost += c;
    }
  printf ("%d wake-ups lost in %d rounds", lost, rounds);
  return lost == 0;
}

/* Waits which overlap, begin and end.  */
static int
come_and_go (void)
{
  int sv[2], tick[2], i;
  double end;
  char c = 0;

  full_pair (sv);
  new_pair (tick);
  for (i = 0; i < 6; i++)
    if (fork () == 0)
      for (;;)
	{
	  struct pollfd p[2] = { { sv[0], POLLIN | POLLOUT, 0 },
				 { tick[0], POLLIN, 0 } };

	  if (poll (p, 2, 500) < 0)
	    _exit (1);
	  if (p[1].revents && recv (tick[0], &c, 1, MSG_DONTWAIT) < 0
	      && errno != EAGAIN)
	    _exit (1);
	}
  for (i = 0, end = now () + 8; now () < end; i++)
    if (write (tick[1], &c, 1) != 1)
      fail ("write");
  new_pair (sv);
  if (write (sv[0], &c, 1) != 1 || read (sv[1], &c, 1) != 1)
    fail ("a new pair");
  printf ("the server is there after %d wake-ups", i);
  return 1;
}

/* An exceptional condition never comes, so this takes its time.  */
static int
exceptional (void)
{
  struct timeval limit = { 0, 300000 };
  socket_t port;
  int s = new_socket (&port), n;
  double start = now ();
  fd_set set;

  if (s < 0)
    fail ("socket");
  FD_ZERO (&set);
  FD_SET (s, &set);
  n = select (s + 1, 0, 0, &set, &limit);
  printf ("select gives %d after %.0f ms of 300", n, (now () - start) * 1e3);
  if (n != 0 || now () - start < .25)
    return 0;
  if (new_socket (&port) < 0)
    fail (", then socket");
  return 1;
}

static const struct
{
  const char *name;
  int (*run) (void);
} cases[] = {
  { "all told", all_told },
  { "none lost", none_lost },
  { "exceptional", exceptional },
  { "come and go", come_and_go },
};

int
main (int argc, char **argv)
{
  unsigned int i, failed = 0;

  if (argc > 1)
    {
      server = file_name_lookup (argv[1], 0, 0);
      if (server == MACH_PORT_NULL)
	error (2, errno, "%s", argv[1]);
    }
  signal (SIGPIPE, SIG_IGN);

  for (i = 0; i < sizeof cases / sizeof cases[0]; i++)
    {
      double start = now ();
      int status, ended = 0;
      pid_t pid;

      if (argc > 2 && strcmp (argv[2], cases[i].name) != 0)
	continue;
      printf ("%s: ", cases[i].name);
      fflush (stdout);
      pid = fork ();
      if (pid == 0)
	{
	  int right;

	  setpgid (0, 0);
	  right = cases[i].run ();
	  fflush (stdout);
	  _exit (! right);
	}
      while (now () - start < 20
	     && ! (ended = waitpid (pid, &status, WNOHANG) == pid))
	usleep (10000);
      kill (-pid, SIGKILL);
      if (! ended)
	{
	  waitpid (pid, &status, 0);
	  printf ("no end");
	}
      if (! ended || status != 0)
	failed++;
      printf (": %s\n", ended && status == 0 ? "right" : "WRONG");
    }
  return failed != 0;
}
