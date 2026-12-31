/* Demuxer for pager library
   Copyright (C) 1993-2014 Free Software Foundation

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

#include <assert-backtrace.h>
#include <error.h>
#include <mach/mig_errors.h>
#include <stdint.h>
#include <pthread.h>
#include <string.h>
#include <sys/resource.h>
#include <errno.h>
#include <stdio.h>
#include <time.h>

#include "priv.h"
#include "memory_object_S.h"
#include "libports/notify_S.h"
#include "queue.h"

/*
  Worker pool for the server functions.

  A pool of receiving threads gets messages from the port bucket and
  puts them into a queue.  A fixed number of consumers actually
  execute the server functions and send the reply.

  The requests to an object O have to be processed in the order in which
  the kernel sent them.  As several threads receive, each waits with its
  message until those before it on the same port are queued: see
  pager_wait_turn.  To keep that order, each worker has a local queue and a
  tag.  If a thread processes a request to O, it sets its tag to a
  unique identifier representing O.  If another thread now dequeues a
  second request to O, it enqueues it to the first workers queue.

  At least one worker thread is necessary.
*/
/* Workers block in lock_request waits on busy pages whose
   faults need a worker to supply them, so a small pool
   self-exhausts.  Keep reserves circulating data_requests. */
#define WORKER_COUNT 48
/* The default 8 MiB HTL thread stacks reserve about 400 MiB of a task's
   virtual address space for one pool (receiver plus 48 workers).  A
   server such as ext2fs runs two pools alongside a 256 MiB disk cache,
   which leaves no headroom below gnumach's default per-task VM limit
   (the physical memory size) on a 1 GiB guest.  Pager request handlers
   are shallow, so a 256 KiB stack keeps them well within the limit.  */
#define WORKER_STACK_SIZE (256 * 1024)

/* An request contains the message received from the port set.  */
struct request
{
  struct item item;
  mig_routine_t routine;
  int pager_port;		/* received on a pager-class port */
  struct port_info *pi;		/* what the payload names, referenced */
};

/* A struct request object is immediately followed by the received
   message.  */
static inline mach_msg_header_t *
request_inp (const struct request *r)
{
  return (mach_msg_header_t *) ((char *) r + sizeof *r);
}

/* A worker.  */
struct worker
{
  struct pager_requests *requests;	/* our pagers request queue */
  struct queue queue;	/* other workers may delegate requests to us */
  unsigned long tag;	/* tag of the object we are working on */
};

/* This is the queue for incoming requests.  The receiving threads
   (more than one: see service_paging_requests) look the service
   routine up, and enqueue the request here.  */
struct pager_requests
{
  struct port_bucket *bucket;
  /* Normally, both queues are the same.  However, when the workers are
     inhibited, a new queue_in is created, but queue_out is left as the
     old value, so the workers drain queue_out but do not receive new
     requests.  */
  struct queue *queue_in;	/* the queue to add to */
  struct queue *queue_out;	/* the queue to take from */
  int asleep;
  pthread_cond_t wakeup;
  pthread_cond_t inhibit_wakeup;
  pthread_cond_t turn;		/* a pager's next message has been queued */
  pthread_mutex_t lock;
  struct worker workers[WORKER_COUNT];
};

/* How long a message waits for the ones sent before it.  Going on without
   them puts them out of order, so this is long: it is there for a receiver
   which never comes back (the reason why there are several) and for a
   message which never gets to the demultiplexer.  */
#define TURN_WAIT_SEC 120

/* Wait until the messages before SEQNO on P's port are queued.  The kernel
   numbers a port's messages in the order in which it gives them out.
   REQUESTS->lock is held.  */
static void
pager_wait_turn (struct pager_requests *requests, struct pager *p,
		 mach_port_seqno_t seqno)
{
  struct timespec deadline;

  if ((int) (seqno - p->next_seqno) <= 0)
    return;

  /* The monotonic clock, so that setting the time cannot end the wait.  */
  clock_gettime (CLOCK_MONOTONIC, &deadline);
  deadline.tv_sec += TURN_WAIT_SEC;
  do
    if (pthread_cond_clockwait (&requests->turn, &requests->lock,
				CLOCK_MONOTONIC, &deadline) == ETIMEDOUT)
      {
	/* The turn may have come while the lock was being taken back.  */
	if ((int) (seqno - p->next_seqno) > 0)
	  fprintf (stderr, "libpager: message %u of a pager has not come, "
		   "going on with %u\n", (unsigned) p->next_seqno,
		   (unsigned) seqno);
	break;
      }
  while ((int) (seqno - p->next_seqno) > 0);
}

/* The message SEQNO of P's port is queued, or never will be.
   REQUESTS->lock is held.  */
static void
pager_pass_turn (struct pager_requests *requests, struct pager *p,
		 mach_port_seqno_t seqno)
{
  if ((int) (seqno + 1 - p->next_seqno) > 0)
    p->next_seqno = seqno + 1;
  pthread_cond_broadcast (&requests->turn);
}

/* Demultiplex a single message directed at a pager port; INP is the
   message received; fill OUTP with the reply.  */
static int
pager_demuxer (struct pager_requests *requests,
	       mach_msg_header_t *inp,
	       mach_msg_header_t *outp)
{
  error_t err = MIG_NO_REPLY;

  mig_routine_t pager_routine;
  mig_routine_t routine;
  int pager_port = 0;
  struct pager *p = NULL;

  /* libports holds a reference to the port while demuxing, so the
     payload names a live port_info here.  Every message of a pager's port
     takes a turn, also one which is not queued.  */
  struct port_info *pi = NULL;
  if (MACH_MSGH_BITS_LOCAL (inp->msgh_bits)
      == MACH_MSG_TYPE_PROTECTED_PAYLOAD)
    {
      pi = (struct port_info *) inp->msgh_protected_payload;
      if (pi && pi->class == _pager_class)
	p = (struct pager *) pi;
    }

  pager_routine = _pager_memory_object_server_routine (inp);
  if (pager_routine)
    {
      /* Remember whether it was a pager port: the worker's lookup runs
	 later, after the port may be torn down.  */
      pager_port = p != NULL;
      routine = pager_routine;
    }
  else if (! (routine = ports_notify_server_routine (inp)))
    {
      if (p)
	{
	  pthread_mutex_lock (&requests->lock);
	  pager_wait_turn (requests, p, inp->msgh_seqno);
	  pager_pass_turn (requests, p, inp->msgh_seqno);
	  pthread_mutex_unlock (&requests->lock);
	}
      return FALSE;
    }

#define MASK	(8u - 1u)
  mach_msg_size_t padded_size = (inp->msgh_size + MASK) & ~MASK;
#undef MASK

  struct request *r = malloc (sizeof *r + padded_size);
  if (r == NULL)
    {
      if (p)
	{
	  pthread_mutex_lock (&requests->lock);
	  pager_wait_turn (requests, p, inp->msgh_seqno);
	  pager_pass_turn (requests, p, inp->msgh_seqno);
	  pthread_mutex_unlock (&requests->lock);
	}
      err = ENOMEM;
      goto out;
    }

  r->routine = routine;
  r->pager_port = pager_port;
  memcpy (request_inp (r), inp, inp->msgh_size);

  /* The message is handled after libports has dropped its reference, and
     the worker looks the payload up only then.  Keep the port_info until
     that is done, so that its memory cannot become another object's.  */
  r->pi = pi;
  if (pi)
    ports_port_ref (pi);

  pthread_mutex_lock (&requests->lock);

  if (p)
    pager_wait_turn (requests, p, inp->msgh_seqno);

  queue_enqueue (requests->queue_in, &r->item);

  if (p)
    pager_pass_turn (requests, p, inp->msgh_seqno);

  /* Awake worker, but only if not inhibited.  */
  if (requests->asleep > 0 && requests->queue_in == requests->queue_out)
      pthread_cond_signal (&requests->wakeup);

  pthread_mutex_unlock (&requests->lock);

  /* A worker thread will reply.  */
  err = MIG_NO_REPLY;

 out:
  ((mig_reply_header_t *) outp)->RetCode = err;
  return TRUE;
}

/* Destroy the port rights carried by a received request, leaving its
   out-of-line memory to the handler that owns it.  The pager
   data_return handler releases its OOL buffer page by page:
   resupplied pages are transferred to the kernel with
   memory_object_data_supply (whose Dealloc transfers the mapping),
   and every other page, including early drops and omitted pages, is
   munmapped.  A whole-range vm_deallocate here would double-free
   those pages; after another request mapped new OOL data into the
   freed address range it would also unmap that live buffer and make
   its handler fault on an unmapped page.

   Mach's mach_msg_destroy releases both port rights and every OOL
   memory mapping, and neither Mach nor MIG provides a helper to
   release only the port rights.  This manual descriptor walk therefore
   mirrors glibc's mach_msg_destroy (including user-space descriptor
   layout and port-right cases) but omits non-port OOL deallocation.

   Port rights, including MOVE_RECEIVE payloads in terminate/copy,
   still have to be released here because handlers treat message port
   arguments as borrowed.  Out-of-line port arrays are copyout
   allocations, not handler-owned data, so release their mapping after
   destroying the rights.  The received msgh_local_port is the
   destination port name and carries no right, so it is not destroyed
   (matching mach_msg_destroy).  No other current pager request carries
   non-port OOL memory; if one is added, its handler must release that
   buffer on every success and error path.  */
static void
pager_destroy_port (mach_port_t port, mach_msg_type_name_t type)
{
  if (!MACH_PORT_VALID (port))
    return;

  /* This mirrors glibc's mach_msg_destroy_port.  The kernel normalizes
     received port descriptors to MOVE_* during copyin (COPY_SEND and
     MAKE_* become MOVE_SEND/MOVE_SEND_ONCE), so MAKE_* and the absent
     COPY_SEND case only matter for parity with that cleanup helper.  */
  switch (type)
    {
    case MACH_MSG_TYPE_MOVE_SEND:
    case MACH_MSG_TYPE_MOVE_SEND_ONCE:
      mach_port_deallocate (mach_task_self (), port);
      break;
    case MACH_MSG_TYPE_MOVE_RECEIVE:
      mach_port_mod_refs (mach_task_self (), port,
			  MACH_PORT_RIGHT_RECEIVE, -1);
      break;
    case MACH_MSG_TYPE_MAKE_SEND:
      mach_port_insert_right (mach_task_self (), port, port,
			      MACH_MSG_TYPE_MAKE_SEND);
      mach_port_deallocate (mach_task_self (), port);
      break;
    case MACH_MSG_TYPE_MAKE_SEND_ONCE:
      mach_port_extract_right (mach_task_self (), port,
			       MACH_MSG_TYPE_MAKE_SEND_ONCE,
			       &port, &type);
      mach_port_deallocate (mach_task_self (), port);
      break;
    }
}

static void
pager_destroy_request_ports (mach_msg_header_t *msg)
{
  mach_msg_bits_t mbits = msg->msgh_bits;
  vm_offset_t saddr;
  vm_offset_t eaddr;

  pager_destroy_port (msg->msgh_remote_port, MACH_MSGH_BITS_REMOTE (mbits));

  if (!(mbits & MACH_MSGH_BITS_COMPLEX)
      || msg->msgh_size < sizeof *msg)
    return;

  saddr = (vm_offset_t) (msg + 1);
  eaddr = (vm_offset_t) msg + msg->msgh_size;
  if (eaddr < saddr)
    return;

  /* Unlike a MIG-generated server routine, this walker parses message
     descriptors by hand, so check every step against msgh_size rather
     than trusting a truncated or malformed body.  Layout and alignment
     match glibc's mach_msg_destroy: received messages use user-space
     alignment, which equals sizeof (vm_offset_t) on supported LP64
     and ILP32 ABIs.  */
  while (saddr < eaddr)
    {
      mach_msg_type_long_t *type;
      mach_msg_type_name_t name;
      mach_msg_type_size_t size;
      mach_msg_type_number_t number;
      boolean_t is_inline;
      uint64_t length;
      vm_offset_t addr;

      if (eaddr - saddr < sizeof (mach_msg_type_t))
	return;
      type = (mach_msg_type_long_t *) saddr;
      is_inline = type->msgtl_header.msgt_inline;
      if (type->msgtl_header.msgt_longform)
	{
	  if (eaddr - saddr < sizeof (mach_msg_type_long_t))
	    return;
	  name = type->msgtl_name;
	  size = type->msgtl_size;
	  number = type->msgtl_number;
	  saddr += sizeof (mach_msg_type_long_t);
	}
      else
	{
	  name = type->msgtl_header.msgt_name;
	  size = type->msgtl_header.msgt_size;
	  number = type->msgtl_header.msgt_number;
	  saddr += sizeof (mach_msg_type_t);
	}

      /* Use 64-bit arithmetic here so a malformed descriptor on a
	 32-bit machine cannot wrap the allocation calculation.  */
      length = (((uint64_t) number * size) + 7) >> 3;
      length = (length + sizeof (vm_offset_t) - 1)
	& ~((uint64_t) sizeof (vm_offset_t) - 1);

      if (is_inline)
	{
	  if (length > eaddr - saddr)
	    return;
	  addr = saddr;
	}
      else
	{
	  if (eaddr - saddr < sizeof (vm_offset_t))
	    return;
	  addr = * (vm_offset_t *) saddr;
	}

      if (MACH_MSG_TYPE_PORT_ANY (name))
	{
	  mach_msg_type_number_t i;

	  if (is_inline)
	    {
	      mach_port_name_inlined_t *ports =
		(mach_port_name_inlined_t *) addr;

	      /* A port field's element count must fit in the inline
		 payload before we index the port array.  */
	      if ((uint64_t) number * sizeof *ports > length)
		return;
	      for (i = 0; i < number; i++)
		pager_destroy_port (ports[i].name, name);
	    }
	  else
	    {
	      mach_port_t *ports = (mach_port_t *) addr;

	      if ((uint64_t) number * sizeof *ports > length)
		return;
	      for (i = 0; i < number; i++)
		pager_destroy_port (ports[i], name);
	      /* munmap goes through vm_deallocate, which rounds to pages.  */
	      if (addr != 0 && length != 0)
		munmap ((void *) addr, (vm_size_t) length);
	    }
	}

      if (is_inline)
	saddr += (vm_offset_t) length;
      else
	saddr += sizeof (vm_offset_t);
    }
}

/* XXX: The libc should provide this function.  */
static void
mig_reply_setup (
	const mach_msg_header_t	*in,
	mach_msg_header_t	*out)
{
      static const mach_msg_type_t RetCodeType = {
        .msgt_name = MACH_MSG_TYPE_INTEGER_32,
        .msgt_size = 32,
        .msgt_number = 1,
        .msgt_inline = TRUE,
        .msgt_longform = FALSE,
        .msgt_deallocate = FALSE,
        .msgt_unused = 0
      };

#define	InP	(in)
#define	OutP	((mig_reply_header_t *) out)
      OutP->Head.msgh_bits =
	MACH_MSGH_BITS(MACH_MSGH_BITS_REMOTE(InP->msgh_bits), 0);
      OutP->Head.msgh_size = sizeof *OutP;
      OutP->Head.msgh_remote_port = InP->msgh_remote_port;
      OutP->Head.msgh_local_port = MACH_PORT_NULL;
      OutP->Head.msgh_seqno = 0;
      OutP->Head.msgh_id = InP->msgh_id + 100;
      OutP->RetCodeType = RetCodeType;
      OutP->RetCode = MIG_BAD_ID;
#undef InP
#undef OutP
}

/* Consumes requests from the queue.  */
static void *
worker_func (void *arg)
{
  struct worker *self = (struct worker *) arg;
  struct pager_requests *requests = self->requests;
  struct request *r = NULL;
  mig_reply_header_t reply_msg;

  while (1)
    {
      int i;
      mach_msg_return_t mr;

      /* Re-enable cancellation between requests (see got_one).  */
      pthread_setcancelstate (PTHREAD_CANCEL_ENABLE, NULL);

      /* Free previous message.  */
      free (r);

      pthread_mutex_lock (&requests->lock);

      /* First, look in our queue for more requests to the object we
	 have been working on lately.  Some other thread might have
	 delegated them to us.  */
      r = queue_dequeue (&self->queue);
      if (r != NULL)
	goto got_one;

      /* Nope.  Clear our tag and...  */
      self->tag = 0;

    get_request_locked:
      /* ... get a request from the global queue instead.  */
      while ((r = queue_dequeue (requests->queue_out)) == NULL)
	{
	  requests->asleep += 1;
	  if (requests->asleep == WORKER_COUNT)
	    pthread_cond_broadcast (&requests->inhibit_wakeup);
	  /* Hurd wait: a cancel returns EINTR with the lock
	     held instead of exiting and stranding it. */
	  pthread_hurd_cond_wait_np (&requests->wakeup,
				     &requests->lock);
	  requests->asleep -= 1;
	}

      for (i = 0; i < WORKER_COUNT; i++)
	if (requests->workers[i].tag
	    == (unsigned long) request_inp (r)->msgh_local_port)
	  {
	    /* Some other thread is working on that object; delegate
	       to it.  It is busy in a handler (a sleeping worker's
	       tag is always 0) and rechecks its queue on return.  */
	    queue_enqueue (&requests->workers[i].queue, &r->item);
	    goto get_request_locked;
	  }

      /* Claim responsibility for this object by setting our tag.  */
      self->tag = (unsigned long) request_inp (r)->msgh_local_port;

    got_one:
      pthread_mutex_unlock (&requests->lock);

      /* Serve with cancellation disabled: handlers hold
	 pager locks across waits, so exiting inside would
	 strand them.  A pending cancel defers to the wait
	 between requests; the top of the loop re-enables. */
      pthread_setcancelstate (PTHREAD_CANCEL_DISABLE, NULL);

      mig_reply_setup (request_inp (r), (mach_msg_header_t *) &reply_msg);

      /* Call the server routine.  */
      _pager_request_from_pager_port = r->pager_port;
      (*r->routine) (request_inp (r), (mach_msg_header_t *) &reply_msg);

      /* What follows is basically the second part of
	 mach_msg_server_timeout.  */
      mig_reply_header_t *request = (mig_reply_header_t *) request_inp (r);
      mig_reply_header_t *reply = &reply_msg;

      /* Release the request's port rights.  Handlers treat
	 control/name as borrowed message copies and own any OOL data
	 pages themselves (see pager_destroy_request_ports), so this is
	 the only release of MOVE_RECEIVE payloads (terminate, copy)
	 and of the MAKE_SEND control/name copies.  Spare the reply port
	 so the error reply below can still be sent.  */
      request->Head.msgh_remote_port = MACH_PORT_NULL;
      pager_destroy_request_ports (&request->Head);

      /* This may be the last reference and run the clean routine.  */
      if (r->pi)
	ports_port_deref (r->pi);

      switch (reply->RetCode)
	{
	case MIG_NO_REPLY:
	  /* The server function wanted no reply sent.
	     Loop for another request.	*/
	  continue;

	default:
	  break;
	}

      if (reply->Head.msgh_remote_port == MACH_PORT_NULL)
	{
	  /* No reply port, so destroy the reply.  */
	  if (reply->Head.msgh_bits & MACH_MSGH_BITS_COMPLEX)
	    mach_msg_destroy (&reply->Head);
	  continue;
	}

      /* Send the reply.  */
      mr = mach_msg (&reply->Head,
		     MACH_SEND_MSG,
		     reply->Head.msgh_size,
		     0,
		     MACH_PORT_NULL,
		     0,
		     MACH_PORT_NULL);

      switch (mr)
	{
	case MACH_SEND_INVALID_DEST:
	  /* The reply can't be delivered, so destroy it.  This error
	     indicates only that the requester went away, so we
	     continue and get the next request.  */
	  mach_msg_destroy (&reply->Head);
	  break;

	default:
	  /* Some other form of lossage; there is not much we can
	     do here.  */
	  error (0, mr, "mach_msg");
	}
    }

  /* Not reached.  */
  return NULL;
}

/* A top-level function for the paging thread that just services paging
   requests.  */
static void *
service_paging_requests (void *arg)
{
  struct pager_requests *requests = arg;

  pthread_setname_np (pthread_self (), "paging_requests");

  int demuxer (mach_msg_header_t *inp,
	       mach_msg_header_t *outp)
  {
    return pager_demuxer (requests, inp, outp);
  }

  /* Use the multithread manager, not the one-thread variant.  The
     receiving thread is the only consumer of the pager port set; if
     it blocks in userspace, every later message (including the
     lock_completed a synchronous lock waiter needs) queues in the
     kernel forever.  The manager keeps another thread in the
     receive whenever one is stuck; the thread timeout retires
     burst-spawned receivers when idle. */
  ports_manage_port_operations_multithread (requests->bucket,
					    demuxer,
					    30 * 1000,
					    0,
					    0);
  /* Not reached.  */
  return NULL;
}

/* Start the worker threads libpager uses to service requests.  */
error_t
pager_start_workers (struct port_bucket *pager_bucket,
		     struct pager_requests **out_requests)
{
  error_t err;
  size_t i;
  pthread_t service_paging_pthread;
  pthread_t worker_pthreads[WORKER_COUNT];
  pthread_attr_t attr;
  struct pager_requests *requests;
  struct rlimit limits = { RLIM_INFINITY, RLIM_INFINITY };

  assert_backtrace (out_requests != NULL);

  /* Lift default address space limits if we are allowed */
  if (setrlimit (RLIMIT_AS, &limits) == -1 && errno != EPERM)
    perror ("error lifting address space limits");

  requests = malloc (sizeof *requests);
  if (requests == NULL)
    {
      err = errno;
      goto error;
    }

  requests->bucket = pager_bucket;
  requests->asleep = 0;

  requests->queue_in = malloc (sizeof *requests->queue_in);
  if (requests->queue_in == NULL)
    {
      err = errno;
      goto free_requests;
    }
  queue_init (requests->queue_in);
  /* Until the workers are inhibited, both queues are the same.  */
  requests->queue_out = requests->queue_in;

  pthread_cond_init (&requests->wakeup, NULL);
  pthread_cond_init (&requests->inhibit_wakeup, NULL);
  pthread_cond_init (&requests->turn, NULL);
  pthread_mutex_init (&requests->lock, NULL);

  pthread_attr_init (&attr);
  pthread_attr_setstacksize (&attr, WORKER_STACK_SIZE);

  /* Make a thread to service paging requests.  */
  err = pthread_create (&service_paging_pthread, &attr,
			service_paging_requests, requests);
  if (err)
    goto free_queue;
  pthread_detach (service_paging_pthread);

  for (i = 0; i < WORKER_COUNT; i++)
    {
      requests->workers[i].requests = requests;
      requests->workers[i].tag = 0;
      queue_init (&requests->workers[i].queue);

      err = pthread_create (&worker_pthreads[i], &attr, &worker_func,
			    &requests->workers[i]);
      if (err)
	goto pthreads_cancel;
      pthread_detach (worker_pthreads[i]);
    }

  *out_requests = requests;
  return 0;

 pthreads_cancel:
  for (size_t j = 0; j < i; ++j)
    {
      pthread_cancel (worker_pthreads[j]);
      pthread_join (worker_pthreads[j], NULL);
    }

  pthread_cancel (service_paging_pthread);
  pthread_join (service_paging_pthread, NULL);

 free_queue:
  free (requests->queue_in);

 free_requests:
  free (requests);

 error:
  *out_requests = NULL;
  return err;
}

error_t
pager_inhibit_workers (struct pager_requests *requests)
{
  error_t err = 0;

  pthread_mutex_lock (&requests->lock);

  /* Check the workers are not already inhibited.  */
  assert_backtrace (requests->queue_out == requests->queue_in);

  /* Any new paging requests will go into a new queue.  */
  struct queue *new_queue = malloc (sizeof *new_queue);
  if (new_queue == NULL)
    {
      err = ENOMEM;
      goto done_locked;
    }
  queue_init (new_queue);
  requests->queue_in = new_queue;

  /* Wait until all the workers are asleep and the queue has been
     drained. All individual worker queues must have been drained, as
     they are populated while the relevant worker is still running, and
     it will always drain its personal queue before sleeping.
     Check that the queue is empty, since it's possible that a request
     came in, was queued and a worker was signalled but the lock was
     acquired here before the worker woke up.  */
  while (requests->asleep < WORKER_COUNT || !queue_empty(requests->queue_out))
    pthread_cond_wait (&requests->inhibit_wakeup, &requests->lock);

done_locked:
  pthread_mutex_unlock (&requests->lock);
  return err;
}

void
pager_resume_workers (struct pager_requests *requests)
{
  pthread_mutex_lock (&requests->lock);

  /* Check the workers are inhibited.  */
  assert_backtrace (requests->queue_out != requests->queue_in);
  assert_backtrace (requests->asleep == WORKER_COUNT);
  assert_backtrace (queue_empty(requests->queue_out));

  /* The queue has been drained and will no longer be used.  */
  free (requests->queue_out);
  requests->queue_out = requests->queue_in;

  /* We need to wake up all workers, as there could be multiple requests
     in the new queue.  */
  pthread_cond_broadcast (&requests->wakeup);

  pthread_mutex_unlock (&requests->lock);
}
