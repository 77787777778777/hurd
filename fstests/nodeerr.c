/* Test a trivfs translator whose underlying node refuses io_restrict_auth.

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

/* The test starts a translator, /hurd/null or the command which it is given,
   and is its underlying node itself.  It can then make the translator's call
   of io_restrict_auth fail.  The translator must pass the error on, and hold
   the same rights afterwards.

   It can also let the translator wait for the answer.  A process which changes
   its user drops its right to the old port as soon as it has the new one, and
   the translator still asks the node then.  It must not be interrupted because
   nobody has a right to the old port any more.

   With -s the translator is a socket server, /hurd/pflocal say.  The failure
   is that of an authentication whose rendezvous port dies, and then the calls
   which take a port are made, each so that it succeeds and so that it fails:
   the translator must release the port once.  */

#include <errno.h>
#include <error.h>
#include <fcntl.h>
#include <hurd.h>
#include <hurd/auth.h>
#include <hurd/fshelp.h>
#include <hurd/fsys.h>
#include <hurd/io.h>
#include <hurd/socket.h>
#include <mach.h>
#include <mach/mig_errors.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

/* The message ids of the calls which a node gets here.  */
#define ID_FILE_CHECK_ACCESS 20009
#define ID_IO_RESTRICT_AUTH 21015
#define ID_IO_DUPLICATE 21016
#define ID_INTERRUPT_OPERATION 33000

/* A name in the translator's space which it does not use itself.  Every call
   takes the next one: the kernel gives a name which was released to the next
   right that the translator gets.  */
static mach_port_name_t spare = 0x7a000;

static mach_port_t node;	/* The underlying node.  */
static task_t server;		/* The translator.  */
static int refuse;		/* The answer to io_restrict_auth.  */
static int refused;
static int late;		/* Answer io_restrict_auth later.  */
static int waiting;		/* A caller of it waits for its answer.  */
static int interrupted;		/* The caller was told to give up.  */
static int failed;

struct reply
{
  mach_msg_header_t head;
  mach_msg_type_t code_type;
  kern_return_t code;
  char pad[4];
  mach_msg_type_t type;
  union
  {
    mach_port_name_inlined_t port;
    struct
    {
      int value;
      char pad[4];
    } number;
  } u;
};

static struct reply late_answer;

static void *
serve (void *arg)
{
  for (;;)
    {
      union
      {
	mach_msg_header_t head;
	char room[4096];
      } in;
      struct reply out;
      mach_msg_size_t size = sizeof (mig_reply_header_t);
      error_t err;

      err = mach_msg (&in.head, MACH_RCV_MSG, 0, sizeof in, node,
		      MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
      if (err)
	error (2, err, "receive");
      if (! MACH_PORT_VALID (in.head.msgh_remote_port))
	continue;

      memset (&out, 0, sizeof out);
      out.head.msgh_bits
	= MACH_MSGH_BITS (MACH_MSGH_BITS_REMOTE (in.head.msgh_bits), 0);
      out.head.msgh_remote_port = in.head.msgh_remote_port;
      out.head.msgh_id = in.head.msgh_id + 100;
      out.code_type.msgt_name = MACH_MSG_TYPE_INTEGER_32;
      out.code_type.msgt_size = 32;
      out.code_type.msgt_number = 1;
      out.code_type.msgt_inline = 1;
      out.type = out.code_type;

      switch (in.head.msgh_id)
	{
	case ID_IO_RESTRICT_AUTH:
	  if (refuse)
	    {
	      out.code = refuse;
	      __atomic_add_fetch (&refused, 1, __ATOMIC_SEQ_CST);
	      break;
	    }
	  /* Fall through.  */
	case ID_IO_DUPLICATE:
	  out.head.msgh_bits |= MACH_MSGH_BITS_COMPLEX;
	  out.type.msgt_name = MACH_MSG_TYPE_MAKE_SEND;
	  out.type.msgt_size = 64;
	  out.u.port.name = node;
	  size = sizeof out;
	  if (in.head.msgh_id == ID_IO_RESTRICT_AUTH
	      && __atomic_load_n (&late, __ATOMIC_SEQ_CST))
	    {
	      late_answer = out;
	      __atomic_store_n (&waiting, 1, __ATOMIC_SEQ_CST);
	      continue;
	    }
	  break;
	case ID_INTERRUPT_OPERATION:
	  /* Do as a server which has too much to do to answer in time.  */
	  __atomic_store_n (&interrupted, 1, __ATOMIC_SEQ_CST);
	  continue;
	case ID_FILE_CHECK_ACCESS:
	  out.u.number.value = O_READ | O_WRITE | O_EXEC;
	  size = sizeof out;
	  break;
	default:
	  out.code = EOPNOTSUPP;
	}

      mach_msg (&out.head, MACH_SEND_MSG, size, 0, MACH_PORT_NULL,
		MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
    }
  return NULL;
}

static error_t
underlying (int flags, file_t *file, mach_msg_type_name_t *type, task_t task,
	    void *cookie)
{
  server = task;
  mach_port_mod_refs (mach_task_self (), task, MACH_PORT_RIGHT_SEND, 1);
  *file = node;
  *type = MACH_MSG_TYPE_MAKE_SEND;
  return 0;
}

static void
check (error_t err, const char *what)
{
  if (err)
    error (2, err, "%s", what);
}

static void
result (const char *name, int ok)
{
  printf ("%s: %s\n", ok ? "pass" : "FAIL", name);
  failed |= ! ok;
}

/* See that the translator holds one right of TYPE under the name SPARE: the
   one which the test gave it.  It has the right of the request as well until
   the request has ended, and one which it releases twice goes in two steps.
   So wait until there is only one, and see that it stays.  */
static int
one_right (mach_port_right_t type)
{
  mach_port_urefs_t refs = 0;
  error_t err = 0;
  int i, same = 0;

  for (i = 0; i < 300 && same < 20; i++)
    {
      usleep (100 * 1000);
      refs = 0;
      err = mach_port_get_refs (server, spare, type, &refs);
      if (err || refs == 0)
	break;
      same = refs == 1 ? same + 1 : 0;
    }
  if (same < 20)
    printf ("%u rights for the rendezvous port, %s\n", refs,
	    err ? strerror (err) : "1 expected");
  return same == 20;
}

/* Reauthenticate ROOT, and see that the translator has afterwards as many
   rights for the rendezvous port as before.  It is given one of its own
   before, so that the name stays when it releases one right too many.  */
static void
reauthenticate (mach_port_t root, const char *name)
{
  mach_port_t rend = mach_reply_port (), new = MACH_PORT_NULL;
  int before = __atomic_load_n (&refused, __ATOMIC_SEQ_CST), i;
  error_t err;

  check (mach_port_insert_right (mach_task_self (), rend, rend,
				 MACH_MSG_TYPE_MAKE_SEND), "insert_right");
  check (mach_port_insert_right (server, ++spare, rend,
				 MACH_MSG_TYPE_COPY_SEND), "insert in server");
  check (io_reauthenticate (root, rend, MACH_MSG_TYPE_COPY_SEND),
	 "io_reauthenticate");
  err = auth_user_authenticate (getauth (), rend, MACH_MSG_TYPE_COPY_SEND,
				&new);
  check (err, "auth_user_authenticate");
  if (refuse)
    for (i = 0; i < 500; i++)
      {
	if (__atomic_load_n (&refused, __ATOMIC_SEQ_CST) != before)
	  break;
	usleep (10 * 1000);
      }
  result (name, one_right (MACH_PORT_RIGHT_SEND));
  if (MACH_PORT_VALID (new))
    mach_port_deallocate (mach_task_self (), new);
  mach_port_deallocate (server, spare);
  mach_port_destroy (mach_task_self (), rend);
}

/* Reauthenticate ROOT, and drop the only right to it as soon as the new port
   is there.  The node answers three seconds later.  */
static void
drop_old_port (mach_port_t root)
{
  mach_port_t rend = mach_reply_port (), new = MACH_PORT_NULL;
  int allowed, i;
  error_t err;

  __atomic_store_n (&late, 1, __ATOMIC_SEQ_CST);
  check (io_reauthenticate (root, rend, MACH_MSG_TYPE_MAKE_SEND),
	 "io_reauthenticate");
  check (auth_user_authenticate (getauth (), rend, MACH_MSG_TYPE_MAKE_SEND,
				 &new), "auth_user_authenticate");
  while (! __atomic_load_n (&waiting, __ATOMIC_SEQ_CST))
    usleep (10 * 1000);
  mach_port_deallocate (mach_task_self (), root);

  for (i = 0; i < 300; i++)
    if (! __atomic_load_n (&interrupted, __ATOMIC_SEQ_CST))
      usleep (10 * 1000);
  if (interrupted)
    {
      printf ("the translator wants to interrupt the call to the node\n");
      sleep (3);		/* It does not wait for ever for that.  */
    }
  __atomic_store_n (&late, 0, __ATOMIC_SEQ_CST);
  mach_msg (&late_answer.head, MACH_SEND_MSG, sizeof late_answer, 0,
	    MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);

  /* This goes through the translator to the node.  */
  err = file_check_access (new, &allowed);
  if (err)
    printf ("file_check_access on the new port gave %s\n", strerror (err));
  result ("io_reauthenticate goes on when the old port is dropped",
	  ! interrupted && ! err);
  mach_port_deallocate (mach_task_self (), new);
  mach_port_destroy (mach_task_self (), rend);
}

/* Start io_reauthenticate on a socket of the translator, which ROOT is, and
   end the rendezvous port before anybody authenticates on it.  The call
   fails then, and the translator must release the port once.  */
static void
reauthenticate_dead (mach_port_t root)
{
  mach_port_t sock, rend = mach_reply_port ();

  check (socket_create (root, SOCK_STREAM, 0, &sock), "socket_create");
  check (mach_port_insert_right (mach_task_self (), rend, rend,
				 MACH_MSG_TYPE_MAKE_SEND), "insert_right");
  check (mach_port_insert_right (server, ++spare, rend,
				 MACH_MSG_TYPE_COPY_SEND), "insert in server");
  check (io_reauthenticate (sock, rend, MACH_MSG_TYPE_COPY_SEND),
	 "io_reauthenticate");
  sleep (1);			/* The server waits for the auth server now.  */
  mach_port_mod_refs (mach_task_self (), rend, MACH_PORT_RIGHT_RECEIVE, -1);
  result ("io_reauthenticate on a port which dies keeps the rights",
	  one_right (MACH_PORT_RIGHT_DEAD_NAME));
  mach_port_deallocate (mach_task_self (), sock);
}

/* Return a name of the translator for PORT which has one right more than the
   translator knows of, so that the name stays when it releases one right too
   many.  The translator has PORT's receive right if OWN is set.  */
static mach_port_name_t
one_more (mach_port_t port, int own)
{
  mach_port_name_t *names;
  mach_port_type_t *types;
  mach_msg_type_number_t nnames, ntypes, i;

  if (! own)
    {
      check (mach_port_insert_right (server, ++spare, port,
				     MACH_MSG_TYPE_COPY_SEND),
	     "insert in server");
      return spare;
    }

  /* The right can only be inserted under the name of the receive right.  */
  check (mach_port_names (server, &names, &nnames, &types, &ntypes),
	 "mach_port_names");
  for (i = 0; i < nnames; i++)
    if ((types[i] & MACH_PORT_TYPE_RECEIVE)
	&& ! mach_port_insert_right (server, names[i], port,
				     MACH_MSG_TYPE_COPY_SEND))
      return names[i];
  error (2, 0, "the translator does not receive on the port");
  return MACH_PORT_NULL;
}

/* A call which passed PORT to the translator has given ERR, and should have
   given WANT.  See that the translator holds no other right for it than the
   one which one_more has put under NAME.  */
static void
released (const char *call, error_t err, error_t want, mach_port_t port,
	  mach_port_name_t name)
{
  mach_port_urefs_t refs = 0;
  char line[100];

  if (err != want)
    printf ("%s gave %s\n", call, err ? strerror (err) : "success");
  mach_port_get_refs (server, name, MACH_PORT_RIGHT_SEND, &refs);
  if (refs != 1)
    printf ("%u rights for the port, 1 expected\n", refs);
  snprintf (line, sizeof line, "%s which %s releases the port once", call,
	    want ? "fails" : "succeeds");
  result (line, err == want && refs == 1);

  /* The next call wants to find one right again.  */
  if (refs == 0)
    check (mach_port_insert_right (server, name, port,
				   MACH_MSG_TYPE_COPY_SEND),
	   "insert in server");
  else if (refs > 1)
    check (mach_port_mod_refs (server, name, MACH_PORT_RIGHT_SEND,
			       1 - (int) refs), "mod_refs in server");
}

static void
socket_calls (mach_port_t root)
{
  mach_port_t sock[4], addr, unbound, port = mach_reply_port ();
  mach_port_name_t name;
  static char data[1024];
  vm_size_t amount;
  error_t err;
  int i;

  for (i = 0; i < 4; i++)
    check (socket_create (root, i < 2 ? SOCK_DGRAM : SOCK_STREAM, 0,
			  &sock[i]), "socket_create");
  check (socket_fabricate_address (root, AF_LOCAL, &addr),
	 "socket_fabricate_address");
  check (socket_fabricate_address (root, AF_LOCAL, &unbound),
	 "socket_fabricate_address");

  name = one_more (addr, 1);
  err = socket_bind (sock[0], addr);
  released ("socket_bind", err, 0, addr, name);
  err = socket_bind (sock[1], addr);
  released ("socket_bind", err, EADDRINUSE, addr, name);
  err = socket_send (sock[1], addr, 0, data, 1, NULL, MACH_MSG_TYPE_COPY_SEND,
		     0, NULL, 0, &amount);
  released ("socket_send to an address", err, 0, addr, name);
  err = socket_connect (sock[1], addr);
  released ("socket_connect", err, 0, addr, name);

  name = one_more (unbound, 1);
  err = socket_connect (sock[1], unbound);
  released ("socket_connect", err, ECONNREFUSED, unbound, name);
  err = socket_send (sock[1], unbound, 0, data, 1, NULL,
		     MACH_MSG_TYPE_COPY_SEND, 0, NULL, 0, &amount);
  released ("socket_send to an address", err, ECONNREFUSED, unbound, name);

  name = one_more (sock[3], 1);
  err = socket_connect2 (sock[2], sock[3]);
  released ("socket_connect2", err, 0, sock[3], name);
  err = socket_connect2 (sock[2], sock[3]);
  released ("socket_connect2", err, EISCONN, sock[3], name);

  /* Send a port to a socket which has no room.  */
  check (mach_port_insert_right (mach_task_self (), port, port,
				 MACH_MSG_TYPE_MAKE_SEND), "insert_right");
  check (io_set_some_openmodes (sock[2], O_NONBLOCK), "io_set_some_openmodes");
  do
    err = socket_send (sock[2], MACH_PORT_NULL, 0, data, sizeof data, NULL,
		       MACH_MSG_TYPE_COPY_SEND, 0, NULL, 0, &amount);
  while (! err);
  if (err != EWOULDBLOCK)
    error (2, err, "filling a socket");
  name = one_more (port, 0);
  err = socket_send (sock[2], MACH_PORT_NULL, 0, data, sizeof data, &port,
		     MACH_MSG_TYPE_COPY_SEND, 1, NULL, 0, &amount);
  released ("socket_send of a port", err, EWOULDBLOCK, port, name);
}

int
main (int argc, char **argv)
{
  static char null[] = "/hurd/null";
  char argz[4096], name[1024];
  size_t len = 0;
  uid_t id = 0;
  mach_port_t dotdot = mach_reply_port ();
  fsys_t control;
  file_t root, file;
  retry_type retry;
  pthread_t thread;
  error_t err;
  int i, sockets;

  setvbuf (stdout, NULL, _IOLBF, 0);
  alarm (120);

  check (mach_port_allocate (mach_task_self (), MACH_PORT_RIGHT_RECEIVE,
			     &node), "mach_port_allocate");
  check (mach_port_insert_right (mach_task_self (), dotdot, dotdot,
				 MACH_MSG_TYPE_MAKE_SEND), "insert_right");
  errno = pthread_create (&thread, NULL, serve, NULL);
  if (errno)
    error (2, errno, "pthread_create");

  sockets = argc > 1 && ! strcmp (argv[1], "-s");
  argc -= sockets, argv += sockets;
  if (argc < 2)
    {
      strcpy (argz, null);
      len = sizeof null;
    }
  else
    for (i = 1; i < argc; len += strlen (argv[i]) + 1, i++)
      {
	if (len + strlen (argv[i]) + 1 > sizeof argz)
	  error (2, E2BIG, "command");
	strcpy (argz + len, argv[i]);
      }

  check (fshelp_start_translator (underlying, NULL, argz, argz, len,
				  60 * 1000, &control), "start the translator");
  /* A socket server cannot be opened for writing.  */
  check (fsys_getroot (control, dotdot, MACH_MSG_TYPE_COPY_SEND, &id, 1,
		       &id, 1, sockets ? 0 : O_READ | O_WRITE, &retry, name, &root),
	 "fsys_getroot");

  if (sockets)
    {
      reauthenticate_dead (root);
      socket_calls (root);
      fsys_goaway (control, FSYS_GOAWAY_FORCE);
      return failed;
    }

  err = io_restrict_auth (root, &file, &id, 1, &id, 1);
  result ("io_restrict_auth", ! err);
  if (! err)
    mach_port_deallocate (mach_task_self (), file);

  reauthenticate (root, "io_reauthenticate");

  refuse = EIO;
  file = MACH_PORT_NULL;
  err = io_restrict_auth (root, &file, &id, 1, &id, 1);
  if (err != EIO)
    printf ("the call gave %s, port %#x\n",
	    err ? strerror (err) : "success", (unsigned) file);
  result ("io_restrict_auth passes on the node's error", err == EIO);

  reauthenticate (root, "io_reauthenticate which fails keeps the rights");

  refuse = 0;
  drop_old_port (root);

  fsys_goaway (control, FSYS_GOAWAY_FORCE);
  return failed;
}
