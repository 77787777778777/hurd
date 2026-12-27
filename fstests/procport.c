/* The process server is asked about a process on a port which is none.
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

/* procport [entry|args|group] asks one question or all.  The server takes the
   receive right of a port of ours with proc_handle_exceptions, so it then
   looks at the messages on that port, but no process belongs to it.  The
   same happens on the port of a process which was killed after it has sent
   its question.  The server must refuse the question; one which does not
   look can crash, and the system then restarts.  Exit status 1 when an
   answer was wrong.  */

#include <errno.h>
#include <error.h>
#include <stdio.h>
#include <string.h>

#include <hurd.h>
#include <hurd/process.h>
#include <mach.h>

static int bad;

static void
check (const char *what, error_t err)
{
  printf ("%s: %s, %s\n", what, err ? strerror (err) : "answered",
	  err == EOPNOTSUPP ? "right" : "WRONG");
  if (err != EOPNOTSUPP)
    bad = 1;
}

int
main (int argc, char **argv)
{
  struct i386_thread_state state;
  mach_port_t port;
  vm_address_t a, b;
  pid_t buf[16], *pids = buf;
  mach_msg_type_number_t npids = 16;
  error_t err;

  setvbuf (stdout, NULL, _IONBF, 0);
  memset (&state, 0, sizeof state);
  err = mach_port_allocate (mach_task_self (), MACH_PORT_RIGHT_RECEIVE, &port);
  if (!err)
    err = mach_port_insert_right (mach_task_self (), port, port,
				  MACH_MSG_TYPE_MAKE_SEND);
  if (!err)
    err = proc_handle_exceptions (getproc (), port, port,
				  MACH_MSG_TYPE_COPY_SEND, i386_THREAD_STATE,
				  (thread_state_t) &state,
				  i386_THREAD_STATE_COUNT);
  if (err)
    error (1, err, "cannot give a port to the process server");

  if (argc < 2 || !strcmp (argv[1], "entry"))
    check ("proc_get_entry", proc_get_entry (port, &a));
  if (argc < 2 || !strcmp (argv[1], "args"))
    check ("proc_get_arg_locations", proc_get_arg_locations (port, &a, &b));
  /* Group 0 is the one of the process which asks.  */
  if (argc < 2 || !strcmp (argv[1], "group"))
    check ("proc_getpgrppids", proc_getpgrppids (port, 0, &pids, &npids));
  return bad;
}
