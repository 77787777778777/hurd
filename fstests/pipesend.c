/* Writing to pipes and local sockets which are full, or nearly.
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

/* pipesend [SERVER [CASE]].  One of the faults looked for here ends the server
   of local sockets, and with it every pipe of the system, so give it one of
   its own:

     settrans -ac /tmp/pf /hurd/pflocal
     pipesend /tmp/pf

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
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static socket_t server;
static char buf[65536];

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

/* Two connected sockets.  With PROTOCOL S_IFIFO they are what pipe makes.  */
static void
new_pair (int type, int protocol, int sv[2])
{
  socket_t port[2];

  if (server == MACH_PORT_NULL)
    {
      if (socketpair (AF_UNIX, type, protocol, sv) < 0)
	fail ("socketpair");
      return;
    }
  errno = (socket_create (server, type, protocol, &port[0])
	   ?: socket_create (server, type, protocol, &port[1])
	   ?: socket_connect2 (port[0], port[1]));
  if (errno)
    fail ("socket");
  sv[0] = openport (port[0], O_RDWR);
  sv[1] = openport (port[1], O_RDWR);
}

/* Write blocks of SIZE until one is refused; return the sum.  */
static size_t
fill (int fd, size_t size)
{
  size_t sum = 0;
  ssize_t n;

  fcntl (fd, F_SETFL, O_NONBLOCK);
  while ((n = write (fd, buf, size)) > 0)
    sum += n;
  if (errno != EAGAIN)
    fail ("write");
  return sum;
}

static ssize_t
send_with_fd (int s, size_t size)
{
  union { char space[CMSG_SPACE (sizeof (int))]; struct cmsghdr align; } u;
  struct iovec iov = { buf, size };
  struct msghdr m = { 0, 0, &iov, 1, &u, sizeof u, 0 };
  struct cmsghdr *c;

  memset (&u, 0, sizeof u);
  c = CMSG_FIRSTHDR (&m);
  c->cmsg_level = SOL_SOCKET;
  c->cmsg_type = SCM_RIGHTS;
  c->cmsg_len = CMSG_LEN (sizeof (int));
  return sendmsg (s, &m, 0);
}

/* Return the size of the next message, *FDS says if a descriptor came.  */
static ssize_t
receive (int s, int *fds)
{
  union { char space[CMSG_SPACE (sizeof (int))]; struct cmsghdr align; } u;
  struct iovec iov = { buf, sizeof buf };
  struct msghdr m = { 0, 0, &iov, 1, &u, sizeof u, 0 };
  ssize_t n = recvmsg (s, &m, MSG_DONTWAIT);

  *fds = n >= 0 && CMSG_FIRSTHDR (&m) != 0;
  return n;
}

/* After a refused write, poll must not say that there is room.  */
static int
refused (int protocol, size_t size)
{
  struct pollfd p = { .events = POLLOUT };
  int sv[2], n;
  size_t sum;

  new_pair (SOCK_STREAM, protocol, sv);
  sum = fill (sv[0], size);
  p.fd = sv[0];
  n = poll (&p, 1, 100);
  printf ("%s, %zu: full with %zu, poll gives %d; ",
	  protocol == S_IFIFO ? "pipe" : "socket", size, sum, n);
  return n == 0;
}

static int
full (void)
{
  return (refused (S_IFIFO, 1) & refused (S_IFIFO, 3000)
	  & refused (0, 1) & refused (0, 3000));
}

/* A write which is larger than the whole buffer goes in part.  */
static int
small_buffer (void)
{
  int sv[2], size = 1024;
  ssize_t n;

  new_pair (SOCK_STREAM, 0, sv);
  if (setsockopt (sv[0], SOL_SOCKET, SO_SNDBUF, &size, sizeof size) < 0)
    fail ("SO_SNDBUF");
  fcntl (sv[0], F_SETFL, O_NONBLOCK);
  n = write (sv[0], buf, 2000);
  printf ("%zd of 2000 bytes go into an empty buffer of 1024", n);
  return n > 0;
}

/* Small writes to a pipe are never mixed.  */
static int
lines (void)
{
  enum { WRITERS = 4, LINES = 2000, LENGTH = 100 };
  int fd[2], i, k, mixed = 0;

  new_pair (SOCK_STREAM, S_IFIFO, fd);
  for (i = 0; i < WRITERS; i++)
    if (fork () == 0)
      {
	memset (buf, 'a' + i, LENGTH);
	for (k = 0; k < LINES; k++)
	  if (write (fd[1], buf, LENGTH) != LENGTH)
	    _exit (1);
	_exit (0);
      }
  usleep (300000);
  for (i = 0; i < WRITERS * LINES; i++)
    {
      ssize_t have = 0, n;

      for (; have < LENGTH; have += n)
	if ((n = read (fd[0], buf + have, LENGTH - have)) <= 0)
	  fail ("read");
      for (k = 1; k < LENGTH && buf[k] == buf[0]; k++)
	;
      mixed += k < LENGTH;
    }
  printf ("%d of %d blocks are mixed", mixed, i);
  return mixed == 0;
}

/* A datagram as large as the buffer fits when that is empty, a larger one
   never.  */
static int
large_datagram (void)
{
  int sv[2], size, status;
  socklen_t len = sizeof size;
  ssize_t n;

  new_pair (SOCK_DGRAM, 0, sv);
  if (getsockopt (sv[0], SOL_SOCKET, SO_SNDBUF, &size, &len) < 0
      || write (sv[0], buf, 1) != 1)
    fail ("write");
  if (fork () == 0)
    {
      alarm (3);
      _exit (write (sv[0], buf, size) != size);
    }
  usleep (200000);
  if (read (sv[1], buf, sizeof buf) != 1 || wait (&status) < 0)
    fail ("read");
  printf ("%d bytes: %s; ", size, status == 0 ? "sent" : "NOT sent");
  alarm (3);
  n = write (sv[0], buf, size + 1);
  printf ("%d bytes: %zd, %s", size + 1, n, strerror (errno));
  return status == 0 && n < 0 && errno == EMSGSIZE;
}

/* Datagrams without data arrive, but not any number of them is kept.  */
static int
empty (void)
{
  int sv[2], sent = 0, received = 0;

  new_pair (SOCK_DGRAM, 0, sv);
  fcntl (sv[0], F_SETFL, O_NONBLOCK);
  while (sent < 5000 && send (sv[0], buf, 0, 0) == 0)
    sent++;
  while (recv (sv[1], buf, sizeof buf, MSG_DONTWAIT) == 0)
    received++;
  printf ("%d sent, %d received", sent, received);
  return sent > 0 && sent < 5000 && received == sent;
}

/* A descriptor which comes with no data.  */
static int
alone (void)
{
  int sv[2], fds;
  ssize_t n;

  new_pair (SOCK_DGRAM, 0, sv);
  if (send_with_fd (sv[0], 0) != 0)
    fail ("sendmsg");
  n = receive (sv[1], &fds);
  printf ("datagram: %zd bytes, %d descriptor; ", n, fds);
  if (n != 0 || ! fds)
    return 0;

  new_pair (SOCK_STREAM, 0, sv);
  if (send_with_fd (sv[0], 0) != 0)
    fail ("sendmsg");
  n = receive (sv[1], &fds);
  printf ("stream: %zd bytes, %s", n, strerror (errno));
  return n < 0 && errno == EAGAIN;
}

static void
interrupt (int sig)
{
}

/* A datagram with a descriptor has to wait, and its sender gives up.  */
static int
given_up (void)
{
  struct sigaction act = { .sa_handler = interrupt };
  int sv[2], fds, more;
  ssize_t n;

  new_pair (SOCK_DGRAM, 0, sv);
  if (write (sv[0], buf, 8000) != 8000)
    fail ("write");
  sigaction (SIGALRM, &act, 0);
  alarm (1);
  n = send_with_fd (sv[0], 12000);
  printf ("sendmsg gives %zd, %s; ", n, strerror (errno));
  if (n >= 0 || errno != EINTR)
    return 0;
  n = receive (sv[1], &fds);
  more = receive (sv[1], &fds);
  printf ("received %zd, then %d, %s", n, more, strerror (errno));
  return n == 8000 && more < 0 && errno == EAGAIN;
}

static const struct
{
  const char *name;
  int (*run) (void);
} cases[] = {
  { "full", full },
  { "small buffer", small_buffer },
  { "lines", lines },
  { "large datagram", large_datagram },
  { "empty datagrams", empty },
  { "descriptor alone", alone },
  { "given up", given_up },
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
