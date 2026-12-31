/* A mach_msg for generated RPC stubs whose send can time out: it gives
   back the port rights which a pseudo-receive left in the message.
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

#include <mach.h>
#include <mach/message.h>
#include <mach/mach_traps.h>
#include "msg-limit.h"

/* When a send times out with the message not taken, ipc_kmsg_copyout_pseudo
   has put a new send right to the destination in msgh_remote_port, a
   send-once right made from the reply port in msgh_local_port and the
   body's port rights back in the message.  A generated stub which only
   gets the error would drop them, and then dealloc its reply port with
   the send-once right in its hand.  Destroy what is in the message and
   put the reply port back, as the stub had it.  */
mach_msg_return_t
msg_limit_mach_msg (mach_msg_header_t *msg, mach_msg_option_t option,
		    mach_msg_size_t send_size, mach_msg_size_t rcv_size,
		    mach_port_t rcv_name, mach_msg_timeout_t timeout,
		    mach_port_t notify)
{
  mach_port_t reply = msg->msgh_local_port;
  mach_msg_return_t err;

  err = __mach_msg (msg, option, send_size, rcv_size, rcv_name, timeout,
		    notify);
  if (err == MACH_SEND_TIMED_OUT || err == MACH_SEND_INTERRUPTED)
    {
      if (MACH_PORT_VALID (msg->msgh_local_port))
	mach_port_deallocate (mach_task_self (), msg->msgh_local_port);
      msg->msgh_local_port = reply;
      mach_msg_destroy (msg);
    }
  return err;
}
