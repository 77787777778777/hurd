 /* Unused memory object interface stubs
   Copyright (C) 1994, 2011 Free Software Foundation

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


#include "priv.h"
#include "memory_object_S.h"
#include <stdio.h>

/* The demuxer worker destroys every request message after its
   handler returns (see demuxer.c).  For memory_object_copy that
   destroy releases the MOVE_RECEIVE new_memory_object port: a
   server overriding this weak stub gets the new port only for the
   duration of the call and must not retain it (or the MAKE_SEND
   obj_ctl copy) past return.  Retaining either would need counted
   references taken here, as the init handler does for the stored
   pair.  No in-tree server overrides this stub.  */
kern_return_t __attribute__((weak))
_pager_S_memory_object_copy (struct pager *p,
			   memory_object_control_t obj_ctl,
			   vm_offset_t off,
			   vm_size_t len,
			   mach_port_t new)
{
  printf ("m_o_copy called\n");
  return EOPNOTSUPP;
}

kern_return_t __attribute__((weak))
_pager_S_memory_object_supply_completed (struct pager *p,
				       mach_port_t ctl,
				       vm_offset_t off,
				       vm_size_t len,
				       kern_return_t result,
				       vm_offset_t err_off)
{
  printf ("m_o_supply_completed called\n");
  return EOPNOTSUPP;
}
