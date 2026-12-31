/* Refused TCP connections leave neither references nor dead names in pfinet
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
   along with the GNU Hurd; see the file COPYING.  If not, write to the
   Free Software Foundation, 675 Mass Ave, Cambridge, MA 02139, USA.  */

/* pfinetnames.  Run as root.

   Find the running pfinet, count the names, send-right references and dead
   names of its task, and then have sixteen threads make fifty refused
   connections at the same time.  Once the worker threads of pfinet have
   gone again (they time out after thirty seconds), count them again, three
   times in all.

   Each refused connection adds a timer to the first timer of the list.
   pfinet then compares the timer thread's port with mach_thread_self (),
   which takes a reference to the calling thread's own port.  Those
   references make the names of the worker threads stay as dead names when
   the threads end.  hurd_thread_self () gives the same name and takes no
   reference.

   Exit status 1 if dead names have come and stayed or the references of
   the names that stay grew, 2 if the test cannot be made, 77 if not root or
   there is no pfinet.  */

#include <errno.h>
#include <error.h>
#include <hurd.h>
#include <hurd/process.h>
#include <mach.h>
#include <mach/mach_port.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define THREADS 16
#define EACH 50
#define ROUNDS 3
/* A fixed small number: the references of the names that stay may grow by
   this much in all three rounds, and no more.  */
#define MAX_MORE_REFS 32
#define WAIT 90

struct snap
{
  mach_port_name_t *names;
  mach_port_urefs_t *urefs;
  unsigned n;
  unsigned long refs;
  unsigned dead;
  unsigned threads;
};

static void
take (task_t task, struct snap *s)
{
  mach_port_name_array_t names;
  mach_port_type_array_t types;
  mach_msg_type_number_t nn = 0, nt = 0;
  thread_array_t th;
  mach_msg_type_number_t nth = 0;
  unsigned j;

  memset (s, 0, sizeof *s);
  if (mach_port_names (task, &names, &nn, &types, &nt))
    error (2, 0, "mach_port_names");

  s->n = nn;
  s->names = malloc (nn ? nn * sizeof *s->names : 1);
  s->urefs = malloc (nn ? nn * sizeof *s->urefs : 1);
  if (!s->names || !s->urefs)
    error (2, errno, "malloc");

  for (j = 0; j < nn; j++)
    {
      mach_port_urefs_t r = 0;
      s->names[j] = names[j];
      s->urefs[j] = 0;
      if (types[j] & MACH_PORT_TYPE_DEAD_NAME)
	s->dead++;
      if ((types[j] & MACH_PORT_TYPE_SEND)
	  && !mach_port_get_refs (task, names[j], MACH_PORT_RIGHT_SEND, &r))
	{
	  s->urefs[j] = r;
	  s->refs += r;
	}
    }

  if (nn)
    vm_deallocate (mach_task_self (), (vm_address_t) names,
		   nn * sizeof *names);
  if (nt)
    vm_deallocate (mach_task_self (), (vm_address_t) types,
		   nt * sizeof *types);

  if (!task_threads (task, &th, &nth))
    {
      s->threads = nth;
      for (j = 0; j < nth; j++)
	mach_port_deallocate (mach_task_self (), th[j]);
      if (nth)
	vm_deallocate (mach_task_self (), (vm_address_t) th,
		       nth * sizeof *th);
    }
}

static void
drop (struct snap *s)
{
  free (s->names);
  free (s->urefs);
}

/* How many references the names present in both snapshots have gained.  */
static long
staying_growth (const struct snap *before, const struct snap *after)
{
  long g = 0;
  unsigned i, j;

  for (j = 0; j < after->n; j++)
    for (i = 0; i < before->n; i++)
      if (before->names[i] == after->names[j])
	{
	  g += (long) after->urefs[j] - (long) before->urefs[i];
	  break;
	}
  return g;
}

static unsigned
count_threads (task_t task)
{
  thread_array_t th;
  mach_msg_type_number_t nth = 0;
  unsigned j;

  if (task_threads (task, &th, &nth))
    return 0;
  for (j = 0; j < nth; j++)
    mach_port_deallocate (mach_task_self (), th[j]);
  if (nth)
    vm_deallocate (mach_task_self (), (vm_address_t) th,
		   nth * sizeof *th);
  return nth;
}

/* Wait for pfinet's thread count to settle at or below WANT, at most WAIT
   seconds.  The worker threads time out after thirty seconds.  The count
   can fall below WANT if threads seen in the first snapshot were already
   idle and have gone; the count must stay the same for four seconds, so
   that a worker still on its way out is not taken for the end.  */
static void
wait_threads (task_t task, unsigned want)
{
  unsigned last = count_threads (task), same = 0;
  int i;

  for (i = 0; i < WAIT * 4; i++)
    {
      unsigned now = count_threads (task);
      if (now <= want && now == last)
	{
	  if (++same >= 16)
	    return;
	}
      else
	{
	  same = 0;
	  last = now;
	}
      usleep (250 * 1000);
    }
  error (2, 0, "pfinet still has %u threads after %d s, not at most %u",
	 count_threads (task), WAIT, want);
}

/* Find the process whose first argument is pfinet.  */
static pid_t
find_pfinet (process_t proc, task_t *result)
{
  pid_t few[256], *pids = few;
  mach_msg_type_number_t np = 256;
  error_t err;
  unsigned i;

  err = proc_getallpids (proc, &pids, &np);
  if (err)
    error (2, err, "proc_getallpids");

  for (i = 0; i < np; i++)
    {
      char buf[512], *args = buf;
      mach_msg_type_number_t len = sizeof buf;
      const char *end, *base;
      int match;

      if (pids[i] == getpid () || proc_getprocargs (proc, pids[i], &args, &len))
	continue;
      end = memchr (args, 0, len);
      if (!end)
	end = args + len;
      base = end;
      while (base > args && base[-1] != '/')
	base--;
      match = end - base == 6 && !memcmp (base, "pfinet", 6);
      if (args != buf)
	vm_deallocate (mach_task_self (), (vm_address_t) args, len);
      if (!match)
	continue;

      *result = MACH_PORT_NULL;
      if (!proc_pid2task (proc, pids[i], result)
	  && MACH_PORT_VALID (*result))
	return pids[i];
    }
  return -1;
}

static pthread_barrier_t barrier;
static int errors;

static void *
client (void *arg)
{
  struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons (9) };
  int i;

  to.sin_addr.s_addr = htonl (INADDR_LOOPBACK);
  pthread_barrier_wait (&barrier);
  for (i = 0; i < EACH; i++)
    {
      int s = socket (AF_INET, SOCK_STREAM, 0);
      int e;

      if (s < 0)
	{
	  __atomic_add_fetch (&errors, 1, __ATOMIC_RELAXED);
	  continue;
	}
      errno = 0;
      if (connect (s, (struct sockaddr *) &to, sizeof to) == 0)
	{
	  __atomic_add_fetch (&errors, 1, __ATOMIC_RELAXED);
	  close (s);
	  continue;
	}
      e = errno;
      close (s);
      if (e != ECONNREFUSED)
	__atomic_add_fetch (&errors, 1, __ATOMIC_RELAXED);
    }
  return NULL;
}

static void
refused (void)
{
  pthread_t th[THREADS];
  unsigned i;
  int e;

  __atomic_store_n (&errors, 0, __ATOMIC_RELAXED);
  if ((e = pthread_barrier_init (&barrier, NULL, THREADS + 1)))
    error (2, e, "pthread_barrier_init");
  for (i = 0; i < THREADS; i++)
    if ((e = pthread_create (&th[i], NULL, client, NULL)))
      error (2, e, "pthread_create");
  pthread_barrier_wait (&barrier);
  for (i = 0; i < THREADS; i++)
    if ((e = pthread_join (th[i], NULL)))
      error (2, e, "pthread_join");
  pthread_barrier_destroy (&barrier);
  if (errors)
    error (2, 0, "%d of %d connections were not refused",
	   errors, THREADS * EACH);
}

int
main (int argc, char **argv)
{
  process_t proc;
  task_t task;
  pid_t pid;
  unsigned base_dead;
  long total_growth = 0;
  int round, bad = 0;

  (void) argc;
  (void) argv;
  if (geteuid () != 0)
    {
      printf ("skip: not root\n");
      return 77;
    }
  proc = getproc ();
  if (proc == MACH_PORT_NULL)
    {
      printf ("skip: no process server\n");
      return 77;
    }
  pid = find_pfinet (proc, &task);
  if (pid < 0)
    {
      printf ("skip: no pfinet\n");
      return 77;
    }

  printf ("pfinet is process %d\n", (int) pid);
  for (round = 1; round <= ROUNDS; round++)
    {
      struct snap before, after;
      long growth;

      take (task, &before);
      if (round == 1)
	base_dead = before.dead;
      printf ("round %d before: %u names, %lu references, %u dead names, "
	      "%u threads\n", round, before.n, before.refs, before.dead,
	      before.threads);
      fflush (stdout);

      refused ();
      wait_threads (task, before.threads);

      take (task, &after);
      printf ("round %d after:  %u names, %lu references, %u dead names, "
	      "%u threads\n", round, after.n, after.refs, after.dead,
	      after.threads);
      fflush (stdout);

      growth = staying_growth (&before, &after);
      total_growth += growth;
      printf ("round %d: references of the names that stay %+ld, "
	      "dead names %u\n", round, growth, after.dead);
      if (after.dead > base_dead)
	{
	  printf ("round %d: dead names have come and stayed\n", round);
	  bad = 1;
	}
      if (growth > MAX_MORE_REFS || total_growth > MAX_MORE_REFS)
	{
	  printf ("round %d: references of the names that stay grew by "
		  "%ld in all, the small number is %d\n",
		  round, total_growth, MAX_MORE_REFS);
	  bad = 1;
	}
      drop (&before);
      drop (&after);
    }

  mach_port_deallocate (mach_task_self (), task);
  mach_port_deallocate (mach_task_self (), proc);
  if (!bad)
    printf ("three rounds: dead names and references are gone\n");
  return bad;
}
