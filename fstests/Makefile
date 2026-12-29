# Copyright (C) 1993, 1994, 1995, 1996 Free Software Foundation, Inc.
# This file is part of the GNU Hurd.
# 
# The GNU Hurd is free software; you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation; either version 2, or (at your option)
# any later version.
#
# The GNU Hurd is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
# 
# You should have received a copy of the GNU General Public License
# along with the GNU Hurd; see the file COPYING.  If not, write to
# the Free Software Foundation, 675 Mass Ave, Cambridge, MA 02139, USA.

dir := fstests
makemode := utilities

SRCS = fstests.c fdtests.c timertest.c opendisk.c connq.c pipeselect.c coredump.c rlock.c pipesend.c cancelearly.c orphan.c procport.c forkkill.c lostwrite.c shorttrans.c new-task-references.c writebehind.c pagercontrol.c blockedsig.c replyright.c portlife.c nodeerr.c maptrunc.c pagerref.c trivfserr.c peercred.c authintr.c filemap.c fullfs.c deadchild.c cutswapped.c storage.c fifoopen.c parent.c
targets = timertest fstests connq pipeselect coredump rlock pipesend cancelearly orphan procport forkkill lostwrite shorttrans new-task-references writebehind pagercontrol blockedsig replyright portlife nodeerr maptrunc pagerref trivfserr peercred authintr filemap fullfs deadchild cutswapped storage fifoopen parent # opendisk fdtests

include ../Makeconf

timertest: timertest.o
fullfs: fullfs.o
parent: parent.o
fstests: fstests.o
rlock: rlock.o
lostwrite: lostwrite.o
writebehind: writebehind.o
peercred: peercred.o
opendisk: opendisk.o
blockedsig: blockedsig.o
connq: connq.o
coredump: coredump.o
shorttrans: shorttrans.o
filemap: filemap.o
cutswapped: cutswapped.o
fdtests: fdtests.o
orphan: orphan.o
authintr: authintr.o auth_requestUser.o
authintr.o: auth_request_U.h
forkkill: forkkill.o
deadchild: deadchild.o
pipeselect: pipeselect.o
pipesend: pipesend.o
cancelearly: cancelearly.o ../libfshelp/libfshelp.a ../libports/libports.a ../libihash/libihash.a ../libshouldbeinlibc/libshouldbeinlibc.a
procport: procport.o
new-task-references: new-task-references.o
replyright: replyright.o
pagercontrol: pagercontrol.o ../libpager/libpager.a ../libports/libports.a ../libihash/libihash.a ../libshouldbeinlibc/libshouldbeinlibc.a
portlife: portlife.o ../libports/libports.a ../libihash/libihash.a ../libshouldbeinlibc/libshouldbeinlibc.a
nodeerr: nodeerr.o ../libfshelp/libfshelp.a ../libports/libports.a ../libihash/libihash.a ../libshouldbeinlibc/libshouldbeinlibc.a
maptrunc: maptrunc.o
pagerref: pagerref.o memory_objectUser.o ../libpager/libpager.a ../libports/libports.a ../libihash/libihash.a ../libshouldbeinlibc/libshouldbeinlibc.a
pagerref-LDFLAGS = -Wl,--wrap=pthread_setcancelstate \
  -Wl,--wrap=_pager_S_memory_object_init \
  -Wl,--wrap=_pager_S_memory_object_data_request \
  -Wl,--wrap=_pager_S_memory_object_data_return
libpager-libsubst = ../libpager/libpager.a
pagerref.o: memory_object_U.h
trivfserr: trivfserr.o ../libtrivfs/libtrivfs.a ../libfshelp/libfshelp.a ../libiohelp/libiohelp.a ../libports/libports.a ../libihash/libihash.a ../libshouldbeinlibc/libshouldbeinlibc.a
# The linker can only change the calls of a static library.
libtrivfs-libsubst = ../libtrivfs/libtrivfs.a
trivfserr-LDFLAGS = $(foreach f, \
	mach_port_mod_refs mach_port_allocate mach_port_deallocate \
	mach_port_destroy ports_create_port iohelp_dup_iouser \
	iohelp_create_complex_iouser iohelp_reauth file_check_access \
	io_restrict_auth io_stat file_utimens file_utimes,-Wl,--wrap=$(f))
storage: storage.o
fifoopen: fifoopen.o
