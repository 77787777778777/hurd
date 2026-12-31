# Makefile for libps
#
#   Copyright (C) 1995,96,99,2002,2012 Free Software Foundation, Inc.
#   Written by Michael I. Bushnell.
#
#   This file is part of the GNU Hurd.
#
#   The GNU Hurd is free software; you can redistribute it and/or
#   modify it under the terms of the GNU General Public License as
#   published by the Free Software Foundation; either version 2, or (at
#   your option) any later version.
#
#   The GNU Hurd is distributed in the hope that it will be useful, but
#   WITHOUT ANY WARRANTY; without even the implied warranty of
#   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
#   General Public License for more details.
#
#   You should have received a copy of the GNU General Public License
#   along with this program; if not, write to the Free Software
#   Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.

dir := libps
makemode := library

libname = libps
SRCS = context.c filters.c fmt.c host.c proclist.c procstat.c spec.c \
	tty.c user.c write.c msg-limit.c ../utils/msgids.c
installhdrs = ps.h
installhdrsubdir = .

HURDLIBS=ihash shouldbeinlibc
OBJS = $(SRCS:.c=.o) msgUser.o termUser.o

msg-MIGUFLAGS = -D'MSG_IMPORTS=waittime 1000; msgoption MACH_SEND_TIMEOUT;' -DUSERPREFIX=ps_
term-MIGUFLAGS = -D'TERM_IMPORTS=waittime 1000; msgoption MACH_SEND_TIMEOUT;' -DUSERPREFIX=ps_
# The stubs call __mach_msg; msg_limit_mach_msg destroys the rights which a
# timed out send gave back.
msgUser.o termUser.o: CPPFLAGS += -D__mach_msg=msg_limit_mach_msg -include $(top_srcdir)/libps/msg-limit.h
../utils/msgids-CPPFLAGS = -DDATADIR=\"${datadir}\"

ps_%.h: %_U.h
	sed 's/_$*_user_/_ps_$*_user_/g' $< > $@

include ../Makeconf
