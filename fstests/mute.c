/* A process that does not answer its messages must not hold up others.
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

   You should have received a copy of the GNU General Public License
   along with the GNU Hurd; see the file COPYING.  If not, write to the
   Free Software Foundation, 675 Mass Ave, Cambridge, MA 02139, USA.  */

/* A process suspends its own signal thread, the one which answers what comes
   to its message port.

   First the process server is asked what the threads of such a process wait
   for, and it asks the process: the answer has to come within LIMIT seconds,
   for two threads and for thirty.

   Then the queue of the message port is filled.  A server that has something
   to tell the process finds no room: the process server when the process gets
   a new process group or when its parent ends, the terminal server when it
   sends SIGIO.  Everybody else has to be served within LIMIT seconds
   meanwhile, and once the signal thread runs again, the process has to know
   its parent and its process group.

   If the process server waits for room, no program starts or ends any more in
   the whole system.  So the process resumes its signal thread after HOLD
   seconds in any case.  Exit status 1 when something took too long or is
   wrong, 2 when the test itself could not go on.  */

#include <errno.h>
#include <error.h>
#include <hurd.h>
#include <hurd/io.h>
#include <hurd/process.h>
#include <mach.h>
#include <pthread.h>
#include <pty.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define LIMIT 5
#define HOLD 10

enum event { NEW_GROUP, PARENT_ENDS, TERMINAL_INPUT };

static const char *const events[] =
  {
    "it gets a new process group",
    "its parent ends",
    "a terminal sends it SIGIO"
  };

/* What the processes of this test tell each other.  */
static struct
{
  volatile pid_t mute;		/* the signal thread of this process sleeps */
  volatile int go;		/* its parent lets the event happen */
  volatile int answer;		/* its signal thread runs again */
  volatile pid_t parent, group;	/* what the process knows then */
} *shared;

static double
now (void)
{
  struct timespec t;

  clock_gettime (CLOCK_MONOTONIC, &t);
  return t.tv_sec + t.tv_nsec / 1e9;
}

/* Print what the step WHAT took since START; return whether it was too
   long.  */
static int
too_long (const char *what, double start)
{
  double t = now () - start;

  printf ("  %s: %.0f ms%s\n", what, t * 1000, t > LIMIT ? ", TOO LONG" : "");
  return t > LIMIT;
}

static void *
sleeper (void *arg)
{
  for (;;)
    pause ();
  return arg;
}

/* Have THREADS threads and suspend the one which answers messages, until
   ANSWER is set or HOLD seconds are over.  Tell from then on which parent and
   process group this process knows.  */
static void __attribute__ ((noreturn))
be_mute (int threads)
{
  thread_t self = mach_thread_self (), *list, signals;
  mach_msg_type_number_t count;
  double since;
  error_t err;

  err = task_threads (mach_task_self (), &list, &count);
  if (err || count != 2)
    error (2, err, "a new process has %u threads", count);
  signals = list[list[0] == self];
  for (; threads > 2; threads--)
    {
      pthread_t thread;

      err = pthread_create (&thread, NULL, sleeper, NULL);
      if (err)
	error (2, err, "pthread_create");
    }
  err = thread_suspend (signals);
  if (err)
    error (2, err, "thread_suspend");

  since = now ();
  shared->mute = getpid ();
  while (! shared->answer && now () - since < HOLD)
    usleep (10000);
  thread_resume (signals);
  for (;;)
    {
      shared->parent = getppid ();
      shared->group = getpgrp ();
      usleep (10000);
    }
}

/* Return the process that does not answer, once it is ready.  */
static pid_t
wait_mute (void)
{
  double start = now ();

  while (! shared->mute)
    {
      if (now () - start > LIMIT)
	error (2, 0, "the process does not get ready");
      usleep (10000);
    }
  return shared->mute;
}

/* Let the process server ask a process what its THREADS threads wait for.  */
static int
ask (int threads)
{
  int flags = PI_FETCH_THREADS | PI_FETCH_THREAD_WAITS;
  mach_msg_type_number_t info_size = 0, waits_size = 0;
  procinfo_t info = NULL;
  data_t waits = NULL;
  int failures;
  double start;
  error_t err;
  pid_t pid;

  memset (shared, 0, sizeof *shared);
  pid = fork ();
  if (pid < 0)
    error (2, errno, "fork");
  if (pid == 0)
    be_mute (threads);
  wait_mute ();
  printf ("a process with %d threads does not answer:\n", threads);

  start = now ();
  err = proc_getprocinfo (getproc (), pid, &flags, &info, &info_size,
			  &waits, &waits_size);
  failures = too_long ("what its threads wait for", start);
  if (err)
    {
      printf ("  proc_getprocinfo: %s\n", strerror (err));
      failures++;
    }
  else if (((struct procinfo *) info)->nthreads != threads)
    {
      printf ("  it has %d threads\n", ((struct procinfo *) info)->nthreads);
      failures++;
    }

  kill (pid, SIGKILL);
  waitpid (pid, NULL, 0);
  return failures;
}

/* Send messages to PORT until there is no room for another one, and return how
   many it took.  They have no meaning, whoever gets them drops them.  */
static int
fill (mach_port_t port)
{
  int count;

  for (count = 0; count < 100; count++)
    {
      mach_msg_header_t message;
      mach_msg_return_t mr;

      memset (&message, 0, sizeof message);
      message.msgh_bits = MACH_MSGH_BITS (MACH_MSG_TYPE_COPY_SEND, 0);
      message.msgh_size = sizeof message;
      message.msgh_remote_port = port;
      mr = mach_msg (&message, MACH_SEND_MSG | MACH_SEND_TIMEOUT,
		     sizeof message, 0, MACH_PORT_NULL, 0, MACH_PORT_NULL);
      if (mr == MACH_SEND_TIMED_OUT)
	return count;
      if (mr != MACH_MSG_SUCCESS)
	error (2, mr, "mach_msg");
    }
  error (2, 0, "there is always room for another message");
  return 0;
}

/* Let EVENT happen to a process whose queue is full.  */
static int
full (enum event event)
{
  int failures, master, slave;
  pid_t pid, parent, other, wanted_parent, wanted_group;
  mach_port_t port, id;
  double start;
  error_t err;

  memset (shared, 0, sizeof *shared);
  if (event == TERMINAL_INPUT
      && openpty (&master, &slave, NULL, NULL, NULL) < 0)
    {
      printf ("there is no pseudo terminal (%s), SIGIO is left out\n",
	      strerror (errno));
      return 0;
    }

  parent = fork ();
  if (parent < 0)
    error (2, errno, "fork");
  if (parent == 0)
    {
      pid = fork ();
      if (pid < 0)
	error (2, errno, "fork");
      if (pid == 0)
	be_mute (2);
      while (! shared->go)
	usleep (10000);
      if (event == PARENT_ENDS)
	_exit (0);
      if (event == NEW_GROUP && setpgid (pid, pid) < 0)
	error (2, errno, "setpgid");
      if (event == TERMINAL_INPUT && write (master, "\n", 1) != 1)
	error (2, errno, "write");
      for (;;)
	pause ();
    }

  pid = wait_mute ();
  err = proc_getmsgport (getproc (), pid, &port);
  if (err)
    error (2, err, "proc_getmsgport");
  if (event == TERMINAL_INPUT)
    {
      err = io_async (getdport (slave), port, MACH_MSG_TYPE_COPY_SEND, &id);
      if (err)
	error (2, err, "io_async");
    }
  printf ("%d messages fill its queue, and ", fill (port));
  printf ("%s:\n", events[event]);
  shared->go = 1;
  usleep (500000);

  start = now ();
  other = fork ();
  if (other < 0)
    error (2, errno, "fork");
  if (other == 0)
    _exit (0);
  waitpid (other, NULL, 0);
  failures = too_long ("fork and waitpid of another one", start);
  if (event == TERMINAL_INPUT)
    {
      struct termios settings;

      start = now ();
      if (tcgetattr (slave, &settings) < 0)
	error (2, errno, "tcgetattr");
      failures += too_long ("tcgetattr of the terminal", start);
    }

  wanted_parent = event == PARENT_ENDS ? 1 : parent;
  wanted_group = event == NEW_GROUP ? pid : getpgrp ();
  shared->answer = 1;
  start = now ();
  while (shared->parent != wanted_parent || shared->group != wanted_group)
    {
      if (now () - start > LIMIT)
	{
	  printf ("  its parent is %d and its group %d, but it knows %d and %d\n",
		  wanted_parent, wanted_group, shared->parent, shared->group);
	  failures++;
	  break;
	}
      usleep (10000);
    }

  kill (pid, SIGKILL);
  kill (parent, SIGKILL);
  waitpid (parent, NULL, 0);
  if (event == TERMINAL_INPUT)
    {
      close (master);
      close (slave);
    }
  mach_port_deallocate (mach_task_self (), port);
  return failures;
}

int
main (void)
{
  int failures;

  setvbuf (stdout, NULL, _IOLBF, 0);
  shared = mmap (NULL, getpagesize (), PROT_READ | PROT_WRITE,
		 MAP_SHARED | MAP_ANONYMOUS, -1, 0);
  if (shared == MAP_FAILED)
    error (2, errno, "mmap");

  failures = ask (2);
  failures += ask (30);
  failures += full (NEW_GROUP);
  failures += full (PARENT_ENDS);
  failures += full (TERMINAL_INPUT);
  printf ("mute: %s\n", failures ? "failed" : "passed");
  return failures != 0;
}
