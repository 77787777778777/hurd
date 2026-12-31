/* Interrupt the two calls of a reauthentication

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
   along with the GNU Hurd.  If not, see <https://www.gnu.org/licenses/>.  */

/* A user and a server call the auth server with the same rendezvous port, and
   the user gets the port which the server gives.  Either call can be
   interrupted at any moment.  Then both must still end, and agree: they
   succeed, and the user has the very port of the server, or both fail.  If a
   user or a server calls a second time with the same port, that call takes the
   place of the first one, and interrupting the first does not matter.

   The test sends the requests itself.  The functions of the C library repeat
   a request which was interrupted by somebody else.

   This asks the auth server of the running system.  If that has a fault here,
   it can end or hang, and with it everything that opens a file.

   authintr two-users | two-servers | any-moment [SECONDS] runs one part, and
   authintr alone all three.  authintr handles N interrupts a call on each of N
   auth handles and gives them up, for a look at what the auth server has left
   of them.  */

#include <errno.h>
#include <error.h>
#include <hurd.h>
#include <hurd/auth.h>
#include <hurd/interrupt.h>
#include <mach.h>
#include <mach/mig_errors.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "auth_request_U.h"

/* Milliseconds after which an answer will not come any more.  */
#define TIMEOUT 10000

struct party
{
  auth_t handle;		/* Nobody else uses it.  */
  mach_port_t reply;		/* Where the answers arrive.  */
  mach_port_t port;		/* What a server gives, what a user has got.  */
};

static auth_t mine;		/* The handle of this program.  */
static mach_port_t rendezvous;

static void
check (error_t err, const char *what)
{
  if (err)
    error (2, err, "%s", what);
}

static void
new_handle (struct party *party)
{
  check (auth_makeauth (mine, NULL, MACH_MSG_TYPE_COPY_SEND, 0,
			NULL, 0, NULL, 0, NULL, 0, NULL, 0, &party->handle),
	 "auth_makeauth");
}

static void
drop_receiver (mach_port_t port)
{
  check (mach_port_mod_refs (mach_task_self (), port,
			     MACH_PORT_RIGHT_RECEIVE, -1), "receive right");
}

static void
call_user (struct party *user)
{
  check (auth_user_authenticate_request (user->handle, user->reply,
					 MACH_MSG_TYPE_MAKE_SEND_ONCE,
					 rendezvous, MACH_MSG_TYPE_MAKE_SEND),
	 "request of a user");
}

static void
call_server (struct party *server)
{
  check (auth_server_authenticate_request (server->handle, server->reply,
					   MACH_MSG_TYPE_MAKE_SEND_ONCE,
					   rendezvous, MACH_MSG_TYPE_MAKE_SEND,
					   server->port,
					   MACH_MSG_TYPE_MAKE_SEND),
	 "request of a server");
}

static void
interrupt (struct party *party)
{
  check (interrupt_operation (party->handle, TIMEOUT), "interruption");
}

/* Receive an answer for PARTY into ERR.  */
static error_t
receive (struct party *party, mach_msg_timeout_t timeout, error_t *err)
{
  union
  {
    mach_msg_header_t head;
    struct
    {
      mig_reply_header_t reply;
      mach_msg_type_t type;
      mach_port_name_inlined_t port;
    } user;
    char space[4096];
  } msg;
  error_t received = mach_msg (&msg.head, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0,
			       sizeof msg, party->reply, timeout,
			       MACH_PORT_NULL);

  if (! received)
    {
      *err = msg.user.reply.RetCode;
      if (! *err && msg.head.msgh_bits & MACH_MSGH_BITS_COMPLEX)
	party->port = msg.user.port.name;
    }
  return received;
}

static error_t
answer (struct party *party, const char *name)
{
  error_t err;
  error_t received = receive (party, TIMEOUT, &err);

  if (received == MACH_RCV_TIMED_OUT)
    {
      printf ("FAIL: the %s gets no answer\n", name);
      exit (1);
    }
  check (received, name);
  return err;
}

static const char *
text (error_t err)
{
  return err ? strerror (err) : "success";
}

/* A user or a server calls twice with the same port, the first call is
   interrupted, and then its partner comes.  */
static int
two_calls (const char *name, void (*call) (struct party *),
	   void (*call_partner) (struct party *))
{
  struct party party[3], *first = &party[0], *second = &party[1];
  struct party *partner = &party[2];
  error_t err, err2, err3;
  int failed;

  for (int i = 0; i < 3; i++)
    {
      new_handle (&party[i]);
      party[i].reply = mach_reply_port ();
      party[i].port = mach_reply_port ();
    }
  rendezvous = mach_reply_port ();
  call (first);
  usleep (200000);
  call (second);
  usleep (200000);
  interrupt (first);
  err = answer (first, "first of two calls");
  call_partner (partner);
  err2 = answer (partner, "partner of the second call");
  err3 = answer (second, "second of two calls");
  failed = err != EINTR || err2 || err3 || second->port != partner->port;
  printf ("%s: two %s with one port: %s, %s, partner: %s\n",
	  failed ? "FAIL" : "PASS", name, text (err), text (err3),
	  text (err2));
  drop_receiver (rendezvous);
  return failed;
}

/* Interrupt the user, or now and then the server, a little later each time.  */
static int
any_moment (int seconds)
{
  struct party user, server;
  time_t end = time (NULL) + seconds;
  int round, done = 0, users = 0, servers = 0;

  new_handle (&user);
  new_handle (&server);
  user.reply = mach_reply_port ();
  server.reply = mach_reply_port ();
  for (round = 0; time (NULL) < end; round++)
    {
      int stop_server = round % 4 == 3;
      error_t user_err, server_err;

      rendezvous = mach_reply_port ();
      server.port = mach_reply_port ();
      if (round % 8 < 4)
	call_user (&user);
      call_server (&server);
      if (round % 8 >= 4)
	call_user (&user);
      for (volatile int i = round % 100 * 300; i > 0; i--)
	;
      interrupt (stop_server ? &server : &user);
      /* The end of the port ends the other call if it still waits.  */
      if (stop_server)
	{
	  server_err = answer (&server, "interrupted server");
	  drop_receiver (rendezvous);
	  user_err = answer (&user, "user of an interrupted server");
	}
      else
	{
	  user_err = answer (&user, "interrupted user");
	  drop_receiver (rendezvous);
	  server_err = answer (&server, "server of an interrupted user");
	}

      if (! user_err && ! server_err && user.port == server.port)
	{
	  mach_port_deallocate (mach_task_self (), user.port);
	  done++;
	}
      else if ((user_err == EINTR || user_err == EINVAL)
	       && (server_err == EINTR || server_err == EINVAL))
	(*(stop_server ? &servers : &users))++;
      else
	{
	  printf ("FAIL: round %d: user: %s, port %u, server: %s, port %u\n",
		  round, text (user_err), (unsigned int) user.port,
		  text (server_err), (unsigned int) server.port);
	  return 1;
	}
      drop_receiver (server.port);
    }
  printf ("PASS: %d rounds: %d done, %d users and %d servers interrupted\n",
	  round, done, users, servers);
  return 0;
}

static void
give_up_handles (int n)
{
  struct party user = { .reply = mach_reply_port () };
  error_t err;

  for (int i = 0; i < n; i++)
    {
      new_handle (&user);
      rendezvous = mach_reply_port ();
      call_user (&user);
      do
	interrupt (&user);
      while (receive (&user, 100, &err) == MACH_RCV_TIMED_OUT);
      if (err != EINTR)
	error (2, err, "interrupted user");
      drop_receiver (rendezvous);
      mach_port_deallocate (mach_task_self (), user.handle);
    }
  printf ("%d handles given up\n", n);
}

int
main (int argc, char **argv)
{
  const char *part = argc > 1 ? argv[1] : NULL;
  int number = argc > 2 ? atoi (argv[2]) : 20;
  int failed = 0;

  setvbuf (stdout, NULL, _IOLBF, 0);
  mine = getauth ();
  if (part && strcmp (part, "handles") == 0)
    {
      give_up_handles (number);
      return 0;
    }
  if (! part || strcmp (part, "two-users") == 0)
    failed |= two_calls ("users", call_user, call_server);
  if (! part || strcmp (part, "two-servers") == 0)
    failed |= two_calls ("servers", call_server, call_user);
  if (! part || strcmp (part, "any-moment") == 0)
    failed |= any_moment (number);
  return failed;
}
