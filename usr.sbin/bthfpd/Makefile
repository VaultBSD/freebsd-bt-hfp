# SPDX-License-Identifier: BSD-2-Clause

BINDIR?=	/usr/local/sbin
MANDIR?=	/usr/local/share/man/man

PROGS=		bthfpd btssp-pair

SRCS.bthfpd=	main.c at.c sdp.c msbc.c dsp.c sco.c audio_cuse.c
SRCS.btssp-pair= btssp-pair.c

MAN.bthfpd=	bthfpd.8
MAN.btssp-pair=

CFLAGS+=	-std=c11 -Wall -Wextra -Werror \
		-I${.CURDIR} -I${.CURDIR}/../../sys

LDADD.bthfpd=	-lbluetooth -lsdp -lcuse -lnetgraph -lpthread -lm
LDADD.btssp-pair= -lbluetooth

.include <bsd.progs.mk>
