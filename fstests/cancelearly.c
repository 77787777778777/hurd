/* An interruption that comes before the server waits.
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

/* When a signal interrupts a call, the C library sends one
   interrupt_operation to the server and then waits for the answer.  The
   server must not lose it, however early it comes.

   libports: another thread serves the interrupt_operation before the request
   itself has been recorded.  Here the port refuses new requests for a while,
   which does not hold back an interrupt_operation.

   libfshelp: the thread has been cancelled before fshelp_fetch_root asks the
   translator.  Here the translator is a port on which nobody answers.

   Exit status 1 when a case failed.  */

#include <errno.h>
#include <error.h>
#include <hurd.h>
#include <hurd/fshelp.h>
#include <hurd/interrupt.h>
#include <hurd/ports.h>
#include <idvec.h>
#include <mach.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/* A request that waits until it is cancelled.  */
#define REQUEST_ID 987600

/* How long an answer may take, in milliseconds.  */
#define LIMIT 5000

static struct port_bucket *bucket;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t never = PTHREAD_COND_INITIALIZER;

static int
demuxer (mach_msg_header_t *in, mach_msg_header_t *out)
{
  mig_reply_header_t *reply = (mig_reply_header_t *) out;

  if (in->msgh_id != REQUEST_ID)
    return ports_interrupt_server (in, out);

  pthread_mutex_lock (&lock);
  while (! pthread_hurd_cond_wait_np (&never, &lock))
    ;
  pthread_mutex_unlock (&lock);
  reply->RetCode = EINTR;
  return 1;
}

static void *
serve (void *arg)
{
  ports_manage_port_operations_multithread (bucket, demuxer, 0, 0, 0);
  return 0;
}

/* Send a request to PORT, whose answer goes to REPLY.  */
static error_t
request (mach_port_t port, mach_port_t reply)
{
  mach_msg_header_t msg;

  memset (&msg, 0, sizeof msg);
  msg.msgh_bits = MACH_MSGH_BITS (MACH_MSG_TYPE_COPY_SEND,
				  MACH_MSG_TYPE_MAKE_SEND_ONCE);
  msg.msgh_size = sizeof msg;
  msg.msgh_remote_port = port;
  msg.msgh_local_port = reply;
  msg.msgh_id = REQUEST_ID;
  return mach_msg (&msg, MACH_SEND_MSG, sizeof msg, 0, MACH_PORT_NULL,
		   MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
}

/* An interruption during a request, or before the request is recorded if
   EARLY.  */
static int
interrupt (const char *name, int early)
{
  struct
  {
    mig_reply_header_t reply;
    char trailer[64];
  } answer;
  struct port_class *class = ports_create_class (0, 0);
  mach_port_t port, reply = mach_reply_port ();
  struct port_info *pi;
  error_t err;

  err = ports_create_port (class, bucket, sizeof *pi, &pi);
  if (err)
    error (2, err, "ports_create_port");
  port = ports_get_send_right (pi);

  if (early)
    {
      err = ports_inhibit_class_rpcs (class);
      if (err)
	error (2, err, "ports_inhibit_class_rpcs");
    }

  err = request (port, reply);
  if (err)
    error (2, err, "cannot send the request");

  /* Let a thread of the server take it.  */
  usleep (200 * 1000);
  err = interrupt_operation (port, LIMIT);
  if (err)
    error (2, err, "interrupt_operation");
  if (early)
    ports_resume_class_rpcs (class);

  err = mach_msg (&answer.reply.Head, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0,
		  sizeof answer, reply, LIMIT, MACH_PORT_NULL);
  if (! err)
    err = answer.reply.RetCode;
  printf ("%s: %s: %s\n", err == EINTR ? "pass" : "FAIL", name,
	  err == EINTR ? "interrupted" : strerror (err));
  return err != EINTR;
}

struct fetch
{
  struct transbox box;
  pthread_mutex_t lock;
  int cancel;
  error_t err;
  int done;
};

static error_t
no_translator (void *cookie1, void *cookie2, uid_t *uid, gid_t *gid,
	       char **argz, mach_msg_type_number_t *argz_len)
{
  return ENOENT;
}

static void *
fetch (void *arg)
{
  struct fetch *f = arg;
  char name[1024];
  retry_type retry;
  file_t root;
  uid_t ids[1] = { 0 };
  struct idvec vec = { .ids = ids, .num = 1, .alloced = 1 };
  struct iouser user = { .uids = &vec, .gids = &vec };

  if (f->cancel)
    hurd_thread_cancel (hurd_thread_self ());
  pthread_mutex_lock (&f->lock);
  f->err = fshelp_fetch_root (&f->box, 0, MACH_PORT_NULL, &user, 0,
			      no_translator, 0, &retry, name, &root);
  pthread_mutex_unlock (&f->lock);
  __atomic_store_n (&f->done, 1, __ATOMIC_RELEASE);
  return 0;
}

/* Ask a translator that does not answer, after a cancellation if CANCEL.  */
static int
translator (const char *name, int cancel)
{
  static struct fetch fetches[2];
  struct fetch *f = &fetches[cancel];
  mach_port_t control = mach_reply_port ();
  pthread_t thread;
  int i, ok;

  mach_port_insert_right (mach_task_self (), control, control,
			  MACH_MSG_TYPE_MAKE_SEND);
  pthread_mutex_init (&f->lock, 0);
  fshelp_transbox_init (&f->box, &f->lock, 0);
  fshelp_set_active (&f->box, control, 1);
  f->cancel = cancel;

  errno = pthread_create (&thread, 0, fetch, f);
  if (errno)
    error (2, errno, "pthread_create");
  for (i = 0; i < (cancel ? LIMIT : 500) / 10; i++)
    {
      if (__atomic_load_n (&f->done, __ATOMIC_ACQUIRE))
	break;
      usleep (10 * 1000);
    }

  ok = __atomic_load_n (&f->done, __ATOMIC_ACQUIRE);
  if (! ok)
    ok = ! cancel;
  else
    ok = cancel && f->err == EINTR;
  printf ("%s: %s: %s\n", ok ? "pass" : "FAIL", name,
	  ! f->done ? "waits" : f->err ? strerror (f->err) : "answered");
  return ! ok;
}

int
main (void)
{
  pthread_t thread;
  int failed = 0;

  setvbuf (stdout, 0, _IOLBF, 0);
  bucket = ports_create_bucket ();
  errno = pthread_create (&thread, 0, serve, 0);
  if (errno)
    error (2, errno, "pthread_create");

  failed |= interrupt ("request which is being served", 0);
  failed |= interrupt ("request which is not recorded yet", 1);
  failed |= translator ("translator, not cancelled", 0);
  failed |= translator ("translator, cancelled before the call", 1);

  /* Threads may still wait.  */
  fflush (stdout);
  _exit (failed);
}
