# SPDX-License-Identifier: BSD-2-Clause

# Match GENERIC kernels built with std.debug (options INVARIANTS), such as
# FreeBSD -CURRENT, where Netgraph encodes INVARIANTS into NG_ABI_VERSION.
# Override with KMOD_INVARIANTS=no for GENERIC-NODEBUG kernels, or pass
# KERNBUILDDIR to use a kernel build directory's opt_global.h directly.
.if !defined(_BT_HFP_KMOD_INC)
_BT_HFP_KMOD_INC=	1
.if !defined(KERNBUILDDIR)
.if !defined(KMOD_INVARIANTS)
.if exists(${SYSDIR}/${MACHINE}/conf/GENERIC) && exists(${SYSDIR}/conf/std.debug)
_GENERIC_HAS_DEBUG!=	grep -c '^[[:space:]]*include[[:space:]]*"std\.debug"' \
			${SYSDIR}/${MACHINE}/conf/GENERIC 2>/dev/null || true
.if ${_GENERIC_HAS_DEBUG} != "0"
KMOD_INVARIANTS=	yes
.endif
.endif
.endif
.if defined(KMOD_INVARIANTS) && ${KMOD_INVARIANTS:tl} == "yes"
CFLAGS+=	-DINVARIANTS -DINVARIANT_SUPPORT
.endif
.endif
.endif
