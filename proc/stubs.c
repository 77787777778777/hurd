/* By-hand stubs for some RPC calls
   Copyright (C) 1994,96,99,2000 Free Software Foundation, Inc.

   This program is free software; you can redistribute it and/or
   modify it under the terms of the GNU General Public License as
   published by the Free Software Foundation; either version 2, or (at
   your option) any later version.

   This program is distributed in the hope that it will be useful, but
   WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
   General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with this program; if not, write to the Free Software
   Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA. */

#include <pthread.h>
#include <stdlib.h>
#include <hurd/hurd_types.h>
#include <hurd/msg.h>
#include <mach/message.h>
#include <string.h>
#include <assert-backtrace.h>
#include <stdio.h>

#include "proc.h"
#include "mutated_ourmsg_U.h"

/* From hurd/msg.defs: */
#define RPCID_SIG_POST 23000


struct msg_sig_post_request
{
  mach_msg_header_t head;
  mach_msg_type_t signaltype;
  int signal;
  mach_msg_type_t sigcode_type;
  natural_t sigcode;
  mach_msg_type_t refporttype;
  mach_port_name_inlined_t refport;
};

/* A signal which its receiver could not take at once.  A thread sends it, and
   waits until there is room.  */
struct blocked_signal
{
  struct blocked_signal *next;
  /* The same signal was sent to the same receiver again since.  */
  int again;
  /* Has a reference of its own for each of its two ports.  */
  struct msg_sig_post_request request;
};

static pthread_mutex_t blocked_lock = PTHREAD_MUTEX_INITIALIZER;
static struct blocked_signal *blocked_signals;	/* Under BLOCKED_LOCK.  */

/* Take BLOCKED, which is in the list, out of it.  BLOCKED_LOCK is held.  */
static void
unlink_blocked_signal (struct blocked_signal *blocked)
{
  struct blocked_signal **prevp = &blocked_signals;

  while (*prevp != blocked)
    prevp = &(*prevp)->next;
  *prevp = blocked->next;
}

static void
free_blocked_signal (struct blocked_signal *blocked)
{
  mach_port_deallocate (mach_task_self (),
			blocked->request.head.msgh_remote_port);
  mach_port_deallocate (mach_task_self (), blocked->request.refport.name);
  free (blocked);
}

/* Send the signal ARG, and once more if it was sent again meanwhile.  */
static void *
blocking_message_send (void *arg)
{
  struct blocked_signal *const blocked = arg;
  error_t err;
  int again;

  pthread_setname_np (pthread_self (), "message_send");

  do
    {
      struct msg_sig_post_request request;

      pthread_mutex_lock (&blocked_lock);
      blocked->again = 0;
      request = blocked->request;
      pthread_mutex_unlock (&blocked_lock);

      err = mach_msg (&request.head, MACH_SEND_MSG, sizeof request, 0,
		      MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);

      switch (err)
	{
	  /* These are the codes that mean a pseudo-receive modified
	     the message buffer and we might need to clean up the send rights.
	     None of them should be possible in our usage.  */
	case MACH_SEND_TIMED_OUT:
	case MACH_SEND_INTERRUPTED:
	case MACH_SEND_INVALID_NOTIFY:
	case MACH_SEND_NO_NOTIFY:
	case MACH_SEND_NOTIFY_IN_PROGRESS:
	  assert_perror_backtrace (err);
	  break;

	default:		/* Other errors are safe to ignore.  */
	  break;
	}

      pthread_mutex_lock (&blocked_lock);
      again = ! err && blocked->again;
      if (! again)
	unlink_blocked_signal (blocked);
      pthread_mutex_unlock (&blocked_lock);
    }
  while (again);

  free_blocked_signal (blocked);

  return 0;
}

/* MESSAGE could not be sent at once, and mach_msg has given back the rights
   in it.  Let a thread send it, or the thread which already does that for the
   same signal and receiver: a signal which is pending does not become pending
   a second time.  So a receiver which does not run costs us one thread for
   each signal, however many there are.  */
static void
send_signal_later (const struct msg_sig_post_request *message)
{
  struct blocked_signal *blocked, *new;
  pthread_t thread;
  error_t err;

  new = malloc (sizeof *new);
  if (! new)
    {
      mach_port_deallocate (mach_task_self (), message->head.msgh_remote_port);
      mach_port_deallocate (mach_task_self (), message->refport.name);
      return;
    }

  new->again = 0;
  new->request = *message;
  /* The rights are ours now.  Send copies of them.  */
  new->request.head.msgh_bits
    = (MACH_MSGH_BITS_COMPLEX
       | MACH_MSGH_BITS (MACH_MSG_TYPE_COPY_SEND,
			 MACH_MSG_TYPE_MAKE_SEND_ONCE));
  new->request.refporttype.msgt_name = MACH_MSG_TYPE_COPY_SEND;

  pthread_mutex_lock (&blocked_lock);
  for (blocked = blocked_signals; blocked; blocked = blocked->next)
    if (blocked->request.head.msgh_remote_port
	== new->request.head.msgh_remote_port
	&& blocked->request.refport.name == new->request.refport.name
	&& blocked->request.signal == new->request.signal)
      break;
  if (blocked)
    {
      blocked->again = 1;
      blocked->request.sigcode = new->request.sigcode;
    }
  else
    {
      new->next = blocked_signals;
      blocked_signals = new;
    }
  pthread_mutex_unlock (&blocked_lock);

  if (blocked)
    {
      free_blocked_signal (new);
      return;
    }

  err = pthread_create (&thread, NULL, blocking_message_send, new);
  if (! err)
    pthread_detach (thread);
  else
    {
      errno = err;
      perror ("pthread_create");
      pthread_mutex_lock (&blocked_lock);
      unlink_blocked_signal (new);
      pthread_mutex_unlock (&blocked_lock);
      free_blocked_signal (new);
    }
}

/* Send signal SIGNO to MSGPORT with REFPORT as reference.  Don't
   block in any fashion.  */
void
send_signal (mach_port_t msgport,
	     int signal,
	     int sigcode,
	     mach_port_t refport)
{
  error_t err;

  /* This message buffer might be modified by mach_msg in some error cases,
     so we cannot safely use a shared static buffer.  */
  struct msg_sig_post_request message =
  {
    .head = {
      /* Message header: */
      .msgh_bits = (MACH_MSGH_BITS_COMPLEX
       | MACH_MSGH_BITS (MACH_MSG_TYPE_COPY_SEND,
			 MACH_MSG_TYPE_MAKE_SEND_ONCE)),
      .msgh_size = sizeof message,
      .msgh_remote_port = msgport,
      .msgh_local_port = MACH_PORT_NULL,
      .msgh_seqno = 0,
      .msgh_id = RPCID_SIG_POST,
    },
    .signaltype = {
      /* Type descriptor for signo */
      .msgt_name = MACH_MSG_TYPE_INTEGER_32,
      .msgt_size = 32,
      .msgt_number = 1,
      .msgt_inline = TRUE,
      .msgt_longform = FALSE,
      .msgt_deallocate = FALSE,
      .msgt_unused = 0
    },
    /* Signal number */
    .signal = signal,
    /* Type descriptor for sigcode */
    .sigcode_type = {
      .msgt_name = MACH_MSG_TYPE_INTEGER_32,
      .msgt_size = 32,
      .msgt_number = 1,
      .msgt_inline = TRUE,
      .msgt_longform = FALSE,
      .msgt_deallocate = FALSE,
      .msgt_unused = 0
    },
    /* Sigcode */
    .sigcode = sigcode,
    .refporttype = {
      /* Type descriptor for refport */
      .msgt_name = MACH_MSG_TYPE_COPY_SEND,
      .msgt_size = 8 * sizeof(mach_port_name_inlined_t),
      .msgt_number = 1,
      .msgt_inline = TRUE,
      .msgt_longform = FALSE,
      .msgt_deallocate = FALSE,
      .msgt_unused = 0
    },
    .refport = {
      .name = refport
    }
  };

  err = mach_msg ((mach_msg_header_t *)&message,
		  MACH_SEND_MSG|MACH_SEND_TIMEOUT, sizeof message, 0,
		  MACH_PORT_NULL, 0, MACH_PORT_NULL);
  switch (err)
    {
    case MACH_SEND_TIMED_OUT:
      /* The send could not complete immediately, and we do not want to
	 block.  The message buffer was modified by a pseudo-receive
	 operation.  */
      send_signal_later (&message);
      break;

      /* These are the other codes that mean a pseudo-receive modified
	 the message buffer and we might need to clean up the send rights.
	 None of them should be possible in our usage.  */
    case MACH_SEND_INTERRUPTED:
    case MACH_SEND_INVALID_NOTIFY:
    case MACH_SEND_NO_NOTIFY:
    case MACH_SEND_NOTIFY_IN_PROGRESS:
      assert_perror_backtrace (err);
      break;

    default:			/* Other errors are safe to ignore.  */
      break;
    }
}

/* msg_proc_newids is sent without waiting; a message meant for the message
   port of a process whose queue is full is sent later by a thread of its
   own.  Only the newest values for a process are kept; a later message
   waits behind the one being sent.  */

struct newids_pending
{
  struct newids_pending *next;
  /* Send rights of our own for the message port and the latest task port.  */
  mach_port_t process;
  mach_port_t task;
  pid_t ppid;
  pid_t pgrp;
  int orphaned;
  int again;			/* newer values came while sending */
};

static pthread_mutex_t newids_lock = PTHREAD_MUTEX_INITIALIZER;
static struct newids_pending *newids_list;	/* Under NEWIDS_LOCK.  */

/* NEWIDS_LOCK is held.  */
static void
unlink_newids_pending (struct newids_pending *p)
{
  struct newids_pending **prevp = &newids_list;

  while (*prevp != p)
    prevp = &(*prevp)->next;
  *prevp = p->next;
}

static void
free_newids_pending (struct newids_pending *p)
{
  if (MACH_PORT_VALID (p->process))
    mach_port_deallocate (mach_task_self (), p->process);
  if (MACH_PORT_VALID (p->task))
    mach_port_deallocate (mach_task_self (), p->task);
  free (p);
}

/* Send what the list entry asks for with msg_proc_newids, waiting as long
   as the receiver needs to take it and for its answer; NEWIDS_LOCK is not
   held while sending.  */
static void *
blocking_newids_send (void *arg)
{
  struct newids_pending *const p = arg;

  pthread_setname_np (pthread_self (), "newids_send");

  for (;;)
    {
      mach_port_t task;
      pid_t ppid, pgrp;
      int orphaned;
      error_t err;
      int again;

      pthread_mutex_lock (&newids_lock);
      task = p->task;
      p->task = MACH_PORT_NULL;
      ppid = p->ppid;
      pgrp = p->pgrp;
      orphaned = p->orphaned;
      p->again = 0;
      pthread_mutex_unlock (&newids_lock);

      if (! MACH_PORT_VALID (task))
	{
	  /* Nothing can be sent without a task port.  */
	  pthread_mutex_lock (&newids_lock);
	  unlink_newids_pending (p);
	  pthread_mutex_unlock (&newids_lock);
	  free_newids_pending (p);
	  return 0;
	}

      err = msg_proc_newids (p->process, task, ppid, pgrp, orphaned);
      mach_port_deallocate (mach_task_self (), task);

      pthread_mutex_lock (&newids_lock);
      again = ! err && p->again;
      if (! again)
	{
	  unlink_newids_pending (p);
	  pthread_mutex_unlock (&newids_lock);
	  free_newids_pending (p);
	  return 0;
	}
      pthread_mutex_unlock (&newids_lock);
    }
}

/* NEWIDS_LOCK is held.  P is waiting to send; the new values replace what
   it has, and its sender sends them after what is on its way.  */
static void
absorb_newids (struct newids_pending *p, mach_port_t task, pid_t ppid,
	       pid_t pgrp, int orphaned)
{
  if (MACH_PORT_VALID (task)
      && mach_port_mod_refs (mach_task_self (), task,
			     MACH_PORT_RIGHT_SEND, 1) == 0)
    {
      if (MACH_PORT_VALID (p->task))
	mach_port_deallocate (mach_task_self (), p->task);
      p->task = task;
    }
  p->ppid = ppid;
  p->pgrp = pgrp;
  p->orphaned = orphaned;
  p->again = 1;
}

/* Tell the process at MSGPORT that its parent, its process group or its
   orphaned status changed, without waiting for the message to fit.  */
void
send_newids (mach_port_t msgport, mach_port_t task, pid_t ppid, pid_t pgrp,
	     int orphaned)
{
  struct newids_pending *p;
  pthread_t thread;
  error_t err;

  pthread_mutex_lock (&newids_lock);
  for (p = newids_list; p; p = p->next)
    if (p->process == msgport)
      break;
  if (p)
    {
      absorb_newids (p, task, ppid, pgrp, orphaned);
      pthread_mutex_unlock (&newids_lock);
      return;
    }
  pthread_mutex_unlock (&newids_lock);

  err = nowait_msg_proc_newids (msgport, task, ppid, pgrp, orphaned);
  if (err != MACH_SEND_TIMED_OUT)
    return;

  /* The queue is full.  Keep our own references to the message port and
     the task port while the message waits.  */
  err = mach_port_mod_refs (mach_task_self (), msgport,
			    MACH_PORT_RIGHT_SEND, 1);
  if (err)
    return;
  err = mach_port_mod_refs (mach_task_self (), task,
			    MACH_PORT_RIGHT_SEND, 1);
  if (err)
    {
      mach_port_deallocate (mach_task_self (), msgport);
      return;
    }
  p = malloc (sizeof *p);
  if (! p)
    {
      mach_port_deallocate (mach_task_self (), task);
      mach_port_deallocate (mach_task_self (), msgport);
      return;
    }
  p->process = msgport;
  p->task = task;
  p->ppid = ppid;
  p->pgrp = pgrp;
  p->orphaned = orphaned;
  p->again = 0;
  pthread_mutex_lock (&newids_lock);
  p->next = newids_list;
  newids_list = p;
  pthread_mutex_unlock (&newids_lock);

  err = pthread_create (&thread, NULL, blocking_newids_send, p);
  if (! err)
    pthread_detach (thread);
  else
    {
      errno = err;
      perror ("pthread_create");
      pthread_mutex_lock (&newids_lock);
      unlink_newids_pending (p);
      pthread_mutex_unlock (&newids_lock);
      free_newids_pending (p);
    }
}
