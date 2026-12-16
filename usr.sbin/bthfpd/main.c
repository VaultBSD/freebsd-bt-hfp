/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#include <sys/param.h>
#include <sys/endian.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/sysctl.h>

#define L2CAP_SOCKET_CHECKED 1
#include <bluetooth.h>
#include <cuse.h>
#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <netgraph.h>
#include <netgraph/bluetooth/include/ng_ubt.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "at.h"
#include "bthfpd.h"

static struct bthfpd_state g_state;
static volatile sig_atomic_t g_codec_switch_req = 0;

void
bthfpd_log(int verbose_only, const char *fmt, ...)
{
	va_list ap;

	if (verbose_only && !g_state.cfg.verbose)
		return;
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fflush(stderr);
}

static void
wakeup_pipe_write(int fd)
{
	static const char b = 'w';
	ssize_t n;

	if (fd < 0)
		return;
	n = write(fd, &b, 1U);
	(void)n;
}

static void
drain_wakeup_pipe(int fd)
{
	char buf[64];

	if (fd < 0)
		return;
	while (read(fd, buf, sizeof(buf)) > 0)
		;
}

void
bthfpd_wakeup_sco(struct bthfpd_state *st)
{

	if (st == NULL)
		return;
	wakeup_pipe_write(st->sco_wakeup_pipe[1]);
}

void
bthfpd_wakeup_all(struct bthfpd_state *st)
{

	if (st == NULL)
		return;
	wakeup_pipe_write(st->sco_wakeup_pipe[1]);
	wakeup_pipe_write(st->rfcomm_wakeup_pipe[1]);
	wakeup_pipe_write(st->ctrl_wakeup_pipe[1]);
}

static void
on_signal(int sig __unused)
{

	g_state.running = 0;
	bthfpd_wakeup_all(&g_state);
}

static void
on_codec_signal(int sig)
{

	g_codec_switch_req = (sig == SIGUSR1) ?
	    HFP_CODEC_MSBC : HFP_CODEC_CVSD;
	bthfpd_wakeup_sco(&g_state);
}

static void
sleep_interruptible(struct bthfpd_state *st, int seconds)
{
	struct timespec start, now;
	long timeout_us = (long)seconds * 1000000L;

	clock_gettime(CLOCK_MONOTONIC, &start);
	while (st->running) {
		struct pollfd pfd;
		long elapsed_us, rem_us;
		int wait_ms, r;

		clock_gettime(CLOCK_MONOTONIC, &now);
		elapsed_us = (now.tv_sec - start.tv_sec) * 1000000L +
		    (now.tv_nsec - start.tv_nsec) / 1000L;
		rem_us = timeout_us - elapsed_us;
		if (rem_us <= 0L)
			break;
		wait_ms = (int)((rem_us + 999L) / 1000L);

		if (st->rfcomm_wakeup_pipe[0] < 0) {
			struct timespec req = { rem_us / 1000000L,
			    (rem_us % 1000000L) * 1000L };

			if (nanosleep(&req, NULL) < 0 && errno == EINTR)
				break;
			continue;
		}
		pfd.fd = st->rfcomm_wakeup_pipe[0];
		pfd.events = POLLIN;
		pfd.revents = 0;
		r = poll(&pfd, 1, wait_ms);
		if (r <= 0) {
			if (r < 0 && errno == EINTR)
				continue;
			break;
		}
		if ((pfd.revents & POLLIN) != 0)
			drain_wakeup_pipe(st->rfcomm_wakeup_pipe[0]);
	}
}

static int
write_all(int fd, const void *buf, size_t len)
{
	const uint8_t *p = buf;
	size_t off = 0;

	while (off < len) {
		ssize_t n = write(fd, p + off, len - off);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return (-1);
		}
		off += (size_t)n;
	}
	return (0);
}

static void
set_ubt_isoc_alt(const char *ubt_node, int alt)
{
	char sysctl_name[64];
	int unit = 0;
	int cur = -1;
	size_t len = sizeof(cur);

	if (sscanf(ubt_node, "ubt%d", &unit) != 1)
		return;
	snprintf(sysctl_name, sizeof(sysctl_name), "dev.ubt.%d.isoc_alt", unit);
	if (sysctlbyname(sysctl_name, &cur, &len, NULL, 0) != 0)
		return;
	if (alt == 0 && cur == 0)
		return;
	/* Bounce through alt 0 to re-arm xHCI isoc pipes cleanly. */
	if (alt != 0 && cur != 0) {
		int zero = 0;

		if (sysctlbyname(sysctl_name, NULL, NULL, &zero,
		    sizeof(zero)) == 0)
			usleep(50000);
	}
	if (sysctlbyname(sysctl_name, NULL, NULL, &alt, sizeof(alt)) == 0) {
		bthfpd_log(0, "switched %s to %d\n", sysctl_name, alt);
		usleep(50000);
	}
}

static void
ensure_sco_netgraph_hook(const char *hci_node, const char *ubt_node)
{
	struct ngm_connect ngc;
	char hci_path[NG_PATHSIZ];
	int csock = -1;
	int rc, saved_errno;

	if (hci_node == NULL || hci_node[0] == '\0' ||
	    ubt_node == NULL || ubt_node[0] == '\0')
		return;

	if (NgMkSockNode(NULL, &csock, NULL) < 0) {
		bthfpd_log(1, "ensure_sco_netgraph_hook: NgMkSockNode: %s\n",
		    strerror(errno));
		return;
	}

	memset(&ngc, 0, sizeof(ngc));
	snprintf(hci_path, sizeof(hci_path), "%s:", hci_node);
	snprintf(ngc.path, sizeof(ngc.path), "btsock_sco:");
	snprintf(ngc.ourhook, sizeof(ngc.ourhook), "sco");
	snprintf(ngc.peerhook, sizeof(ngc.peerhook), "%ssco", ubt_node);

	rc = NgSendMsg(csock, hci_path, NGM_GENERIC_COOKIE, NGM_CONNECT,
	    &ngc, sizeof(ngc));
	saved_errno = errno;
	close(csock);

	if (rc >= 0) {
		bthfpd_log(0, "connected %s:sco <-> btsock_sco:%ssco\n",
		    hci_node, ubt_node);
		usleep(50000);
	} else if (saved_errno != EISCONN && saved_errno != EEXIST) {
		bthfpd_log(1,
		    "ensure_sco_netgraph_hook(%s -> btsock_sco:%ssco): %s\n",
		    hci_node, ubt_node, strerror(saved_errno));
	}
}

static int
open_esco_socket(struct bthfpd_state *st, int codec,
    struct ng_btsocket_sco_esco_info *info)
{
	struct sockaddr_sco sa;
	uint16_t voice;
	socklen_t optlen;
	int fd, mtu = 0;

	ensure_sco_netgraph_hook(st->cfg.hci_node, st->cfg.ubt_node);

	if (codec == HFP_CODEC_MSBC)
		set_ubt_isoc_alt(st->cfg.ubt_node, 6);
	else
		set_ubt_isoc_alt(st->cfg.ubt_node, 2);

	fd = socket(PF_BLUETOOTH, SOCK_SEQPACKET, BLUETOOTH_PROTO_SCO);
	if (fd < 0) {
		warn("socket(BLUETOOTH_PROTO_SCO)");
		return (-1);
	}

	voice = (codec == HFP_CODEC_MSBC) ?
	    NG_HCI_VOICE_TRANSPARENT : NG_HCI_VOICE_CVSD;
	if (setsockopt(fd, SOL_SCO, SO_SCO_VOICE, &voice, sizeof(voice)) < 0)
		warn("setsockopt(SO_SCO_VOICE=%#x)", voice);

	memset(&sa, 0, sizeof(sa));
	sa.sco_len = sizeof(sa);
	sa.sco_family = AF_BLUETOOTH;
	memcpy(&sa.sco_bdaddr, &st->local_bdaddr, sizeof(sa.sco_bdaddr));
	if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
		warn("bind(SCO)");
		close(fd);
		return (-1);
	}

	memset(&sa, 0, sizeof(sa));
	sa.sco_len = sizeof(sa);
	sa.sco_family = AF_BLUETOOTH;
	memcpy(&sa.sco_bdaddr, &st->cfg.remote_bdaddr, sizeof(sa.sco_bdaddr));

	bthfpd_log(0, "opening eSCO audio link (%s, voice=%#04x)...\n",
	    (codec == HFP_CODEC_MSBC) ? "mSBC 16kHz" : "CVSD 8kHz", voice);

	if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
		warn("connect(SCO)");
		close(fd);
		return (-1);
	}

	memset(info, 0, sizeof(*info));
	optlen = sizeof(*info);
	if (getsockopt(fd, SOL_SCO, SO_SCO_ESCO_INFO, info, &optlen) == 0) {
		bthfpd_log(0,
		    "eSCO connected: handle=%u link_type=%#x rx=%u tx=%u "
		    "air_mode=%#x\n",
		    info->con_handle, info->link_type, info->rx_pkt_len,
		    info->tx_pkt_len, info->air_mode);
	} else {
		optlen = sizeof(mtu);
		if (getsockopt(fd, SOL_SCO, SO_SCO_MTU, &mtu, &optlen) == 0) {
			info->rx_pkt_len = (uint16_t)mtu;
			info->tx_pkt_len = (uint16_t)mtu;
		}
	}

	if (info->tx_pkt_len == 0)
		info->tx_pkt_len = (codec == HFP_CODEC_MSBC) ? 60 : 48;

	return (fd);
}

void
bthfpd_timespec_add_ns(struct timespec *ts, long ns)
{

	ts->tv_nsec += ns;
	while (ts->tv_nsec >= 1000000000L) {
		ts->tv_nsec -= 1000000000L;
		ts->tv_sec++;
	}
}

static long
timespec_diff_us(const struct timespec *a, const struct timespec *b)
{

	return ((a->tv_sec - b->tv_sec) * 1000000L +
	    (a->tv_nsec - b->tv_nsec) / 1000L);
}

static int
pump_sco_tx_frame(struct bthfpd_state *st, int sco_fd, int codec,
    size_t tx_samples, size_t tx_bytes, bool *tx_primed, int16_t *last_sample)
{
	uint8_t txbuf[96];
	int16_t pcm_tx[MSBC_SAMPLES_PER_FRAME];
	size_t got, i;
	bool wake_poll;

	memset(pcm_tx, 0, sizeof(pcm_tx));
	pthread_mutex_lock(&st->audio_mtx);
	if (!*tx_primed) {
		if (st->tx_ring.count >= tx_samples * 2) {
			*tx_primed = true;
			got = bthfpd_ring_pop(&st->tx_ring, pcm_tx,
			    tx_samples);
		} else {
			got = 0;
		}
	} else {
		got = bthfpd_ring_pop(&st->tx_ring, pcm_tx, tx_samples);
		if (got > 0 && got < tx_samples) {
			int16_t tail = pcm_tx[got - 1];
			size_t rem = tx_samples - got;

			for (i = 0; i < rem; i++) {
				pcm_tx[got + i] = (int16_t)((long)tail *
				    (long)(rem - i) / (long)(rem + 1));
			}
			*tx_primed = false;
			*last_sample = 0;
		} else if (got == 0) {
			if (*last_sample != 0) {
				for (i = 0; i < tx_samples; i++) {
					pcm_tx[i] = (int16_t)((long)*last_sample *
					    (long)(tx_samples - i) /
					    (long)(tx_samples + 1));
				}
			}
			*tx_primed = false;
			*last_sample = 0;
		}
	}
	wake_poll = bthfpd_audio_tx_notify_locked(st, got > 0);
	pthread_mutex_unlock(&st->audio_mtx);

	if (wake_poll)
		cuse_poll_wakeup();

	if (got == tx_samples && tx_samples > 0)
		*last_sample = pcm_tx[tx_samples - 1];

	bthfpd_apply_play_volume(pcm_tx, tx_samples,
	    atomic_load(&st->play_vol_pct));

	if (codec == HFP_CODEC_MSBC) {
		msbc_encode_esco(&st->msbc_enc, pcm_tx, txbuf);
	} else {
		for (i = 0; i < tx_samples; i++)
			le16enc(txbuf + i * 2, (uint16_t)pcm_tx[i]);
	}

	if (send(sco_fd, txbuf, tx_bytes, 0) < 0) {
		if (errno != ENOBUFS && errno != EAGAIN)
			return (-1);
	}
	return (0);
}

static void
pump_sco_loop(struct bthfpd_state *st, int sco_fd, int codec,
    const struct ng_btsocket_sco_esco_info *info)
{
	struct pollfd pfds[2];
	struct timespec next_tx, now;
	uint8_t rxbuf[256];
	int16_t pcm_rx[MSBC_SAMPLES_PER_FRAME * 4];
	size_t tx_bytes, tx_samples;
	long interval_ns;
	bool tx_primed = false;
	int16_t last_sample = 0;

	msbc_enc_init(&st->msbc_enc);
	msbc_dec_init(&st->msbc_dec);
	bthfpd_dsp_init(&st->rx_dsp,
	    (codec == HFP_CODEC_MSBC) ? 16000 : 8000);

	if (codec == HFP_CODEC_MSBC) {
		tx_bytes = MSBC_ESCO_PACKET_BYTES;
		tx_samples = MSBC_SAMPLES_PER_FRAME;
		interval_ns = 7500000L;	/* 7.5 ms */
	} else {
		/*
		 * USB ISOC alt=2 uses 3 * 17 - 3 = 48B CVSD payloads (3 ms) so
		 * each SCO packet aligns with USB ISOC frame boundaries.
		 */
		tx_bytes = bthfpd_cvsd_tx_bytes(info->tx_pkt_len);
		tx_samples = tx_bytes / sizeof(int16_t);
		interval_ns = bthfpd_cvsd_interval_ns(tx_bytes);
	}

	clock_gettime(CLOCK_MONOTONIC, &next_tx);

	while (st->running) {
		bool want, is_paused;
		nfds_t nfds = 1;
		long rem_us;
		int wait_ms;
		int r;

		pthread_mutex_lock(&st->audio_mtx);
		is_paused = st->paused;
		pthread_mutex_unlock(&st->audio_mtx);

		pthread_mutex_lock(&st->lock);
		want = st->sco_want && st->slc_ready && !is_paused;
		pthread_mutex_unlock(&st->lock);
		if (!want || g_codec_switch_req != 0) {
			if (g_codec_switch_req != 0)
				bthfpd_log(0,
				    "runtime codec switch requested -> %s\n",
				    (g_codec_switch_req == HFP_CODEC_MSBC) ?
				    "mSBC 16kHz" : "CVSD 8kHz");
			else
				bthfpd_log(1, "pump_sco_loop exit: want=0\n");
			break;
		}

		clock_gettime(CLOCK_MONOTONIC, &now);
		rem_us = timespec_diff_us(&next_tx, &now);
		if (rem_us <= 0L)
			wait_ms = 0;
		else {
			wait_ms = (int)(rem_us / 1000L);
			if (wait_ms > 10)
				wait_ms = 10;
		}

		pfds[0].fd = sco_fd;
		pfds[0].events = POLLIN;
		pfds[0].revents = 0;
		if (st->sco_wakeup_pipe[0] >= 0) {
			pfds[1].fd = st->sco_wakeup_pipe[0];
			pfds[1].events = POLLIN;
			pfds[1].revents = 0;
			nfds = 2;
		}

		r = poll(pfds, nfds, wait_ms);
		if (r < 0 && errno != EINTR) {
			bthfpd_log(1, "pump_sco_loop exit: poll err=%d\n",
			    errno);
			break;
		}
		if (r > 0 && nfds > 1 && (pfds[1].revents & POLLIN) != 0) {
			drain_wakeup_pipe(st->sco_wakeup_pipe[0]);
			continue;
		}
		if (r > 0 && (pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
			bthfpd_log(1, "pump_sco_loop exit: poll revents=%#x\n",
			    pfds[0].revents);
			break;
		}
		if (r > 0 && (pfds[0].revents & POLLIN) != 0) {
			ssize_t n = recv(sco_fd, rxbuf, sizeof(rxbuf), 0);

			if (n <= 0) {
				bthfpd_log(1,
				    "pump_sco_loop exit: recv=%zd errno=%d\n",
				    n, errno);
				break;
			}
			if (codec == HFP_CODEC_MSBC) {
				int ns = msbc_decode_esco_stream(&st->msbc_dec,
				    rxbuf, (size_t)n, pcm_rx, nitems(pcm_rx));
				if (ns > 0) {
					if (!st->cfg.no_dsp)
						bthfpd_dsp_process_rx(
						    &st->rx_dsp, pcm_rx,
						    (size_t)ns);
					bthfpd_audio_push_rx(st, pcm_rx,
					    (size_t)ns);
				}
			} else {
				size_t ns = (size_t)n / sizeof(int16_t);
				size_t k;

				for (k = 0; k < ns && k < nitems(pcm_rx); k++)
					pcm_rx[k] = (int16_t)le16dec(rxbuf + k * 2);
				if (k > 0) {
					if (!st->cfg.no_dsp)
						bthfpd_dsp_process_rx(
						    &st->rx_dsp, pcm_rx,
						    k);
					bthfpd_audio_push_rx(st, pcm_rx, k);
				}
			}
		}

		clock_gettime(CLOCK_MONOTONIC, &now);
		if (timespec_diff_us(&now, &next_tx) >= 0) {
			if (pump_sco_tx_frame(st, sco_fd, codec, tx_samples,
			    tx_bytes, &tx_primed, &last_sample) < 0) {
				bthfpd_log(1, "pump_sco_loop exit: tx errno=%d\n",
				    errno);
				break;
			}
			bthfpd_timespec_add_ns(&next_tx, interval_ns);
			if (timespec_diff_us(&now, &next_tx) > 50000L)
				next_tx = now;
		}
	}
}

static void *
sco_thread_fn(void *arg)
{
	struct bthfpd_state *st = arg;

	while (st->running) {
		struct ng_btsocket_sco_esco_info info;
		int codec, fd;
		bool need_bcs = false;

		pthread_mutex_lock(&st->lock);
		while (st->running) {
			bool is_paused;

			pthread_mutex_lock(&st->audio_mtx);
			is_paused = st->paused;
			pthread_mutex_unlock(&st->audio_mtx);

			if (g_codec_switch_req != 0) {
				int req = (int)g_codec_switch_req;

				g_codec_switch_req = 0;
				st->cfg.codec_pref = (req == HFP_CODEC_MSBC) ?
				    BTHFPD_CODEC_MSBC : BTHFPD_CODEC_CVSD;
				st->active_codec = req;
				st->bcs_confirmed = 0;
			}
			if (st->sco_want && st->slc_ready && !is_paused)
				break;
			pthread_cond_wait(&st->sco_cv, &st->lock);
		}
		if (!st->running) {
			pthread_mutex_unlock(&st->lock);
			break;
		}

		if (g_codec_switch_req != 0) {
			int req = (int)g_codec_switch_req;

			g_codec_switch_req = 0;
			st->cfg.codec_pref = (req == HFP_CODEC_MSBC) ?
			    BTHFPD_CODEC_MSBC : BTHFPD_CODEC_CVSD;
			st->bcs_confirmed = 0;
		}

		if (st->active_profile == BTHFPD_PROFILE_HFP &&
		    st->codec_neg_enabled && st->bcs_confirmed == 0) {
			codec = (st->hf_supports_msbc &&
			    st->cfg.codec_pref != BTHFPD_CODEC_CVSD) ?
			    HFP_CODEC_MSBC : HFP_CODEC_CVSD;
			st->bcs_pending = codec;
			need_bcs = true;
		} else {
			codec = (st->bcs_confirmed != 0) ?
			    st->bcs_confirmed : st->active_codec;
		}
		pthread_mutex_unlock(&st->lock);

		if (need_bcs) {
			char msg[32];
			struct timespec bcs_deadline;
			int n;

			n = bthfpd_at_format_bcs(msg, sizeof(msg), codec);
			if (n > 0 && st->rfcomm_fd >= 0) {
				bthfpd_log(0, "TX AT: +BCS: %d\n", codec);
				write_all(st->rfcomm_fd, msg, (size_t)n);
			}
			clock_gettime(st->sco_cv_clock, &bcs_deadline);
			bcs_deadline.tv_sec += 3;
			pthread_mutex_lock(&st->lock);
			while (st->running && st->sco_want &&
			    st->bcs_confirmed == 0) {
				if (pthread_cond_timedwait(&st->sco_cv,
				    &st->lock, &bcs_deadline) == ETIMEDOUT)
					break;
			}
			if (st->bcs_confirmed != 0)
				codec = st->bcs_confirmed;
			else if (st->sco_want) {
				bthfpd_log(0,
				    "AT+BCS timeout, falling back to CVSD\n");
				codec = HFP_CODEC_CVSD;
			}
			pthread_mutex_unlock(&st->lock);
		}

		if (!st->running || !st->sco_want)
			continue;

		fd = open_esco_socket(st, codec, &info);
		if (fd < 0) {
			if (codec == HFP_CODEC_MSBC &&
			    st->cfg.codec_pref == BTHFPD_CODEC_AUTO) {
				bthfpd_log(0,
				    "mSBC eSCO failed, retrying CVSD\n");
				fd = open_esco_socket(st, HFP_CODEC_CVSD,
				    &info);
				codec = HFP_CODEC_CVSD;
			}
		}
		if (fd < 0) {
			sleep(1);
			continue;
		}

		pthread_mutex_lock(&st->lock);
		st->sco_fd = fd;
		st->sco_active = true;
		st->active_codec = codec;
		pthread_mutex_unlock(&st->lock);

		pump_sco_loop(st, fd, codec, &info);

		close(fd);
		set_ubt_isoc_alt(st->cfg.ubt_node, 0);
		pthread_mutex_lock(&st->audio_mtx);
		st->rx_ring.head = st->rx_ring.tail = st->rx_ring.count = 0;
		st->tx_ring.head = st->tx_ring.tail = st->tx_ring.count = 0;
		st->poll_rx_armed = false;
		st->poll_tx_armed = false;
		pthread_mutex_unlock(&st->audio_mtx);
		cuse_poll_wakeup();
		pthread_mutex_lock(&st->lock);
		st->sco_active = false;
		st->sco_fd = -1;
		st->bcs_confirmed = 0;
		if (g_codec_switch_req != 0) {
			int req = (int)g_codec_switch_req;

			g_codec_switch_req = 0;
			st->cfg.codec_pref = (req == HFP_CODEC_MSBC) ?
			    BTHFPD_CODEC_MSBC : BTHFPD_CODEC_CVSD;
		}
		pthread_cond_broadcast(&st->sco_cv);
		pthread_mutex_unlock(&st->lock);
		bthfpd_log(0, "eSCO audio link closed\n");
	}
	return (NULL);
}

static int
hci_cmd_sync(int hfd, uint16_t opcode, void *param, size_t plen, void *rp,
    size_t rlen)
{
	struct bt_devreq req;

	memset(&req, 0, sizeof(req));
	req.opcode = opcode;
	req.cparam = param;
	req.clen = plen;
	req.rparam = rp;
	req.rlen = rlen;

	if (bt_devreq(hfd, &req, 3) < 0)
		return (-1);
	if (rlen > 0 && ((uint8_t *)rp)[0] != 0)
		return (-1);
	return (0);
}

static void
ensure_ssp_enabled(int hfd)
{
	uint8_t rp[2], orig_scan = 0x02, ssp = 0, sc = 0, zero = 0, one = 1;

	memset(rp, 0, sizeof(rp));
	if (hci_cmd_sync(hfd, NG_HCI_OPCODE(NG_HCI_OGF_HC_BASEBAND, 0x0055),
	    NULL, 0, rp, sizeof(rp)) == 0)
		ssp = rp[1];

	memset(rp, 0, sizeof(rp));
	if (hci_cmd_sync(hfd, NG_HCI_OPCODE(NG_HCI_OGF_HC_BASEBAND, 0x0079),
	    NULL, 0, rp, sizeof(rp)) == 0)
		sc = rp[1];

	if (ssp == 1 && sc == 1)
		return;

	memset(rp, 0, sizeof(rp));
	if (hci_cmd_sync(hfd, NG_HCI_OPCODE(NG_HCI_OGF_HC_BASEBAND,
	    NG_HCI_OCF_READ_SCAN_ENABLE), NULL, 0, rp, sizeof(rp)) == 0)
		orig_scan = rp[1];

	if (orig_scan != 0)
		(void)hci_cmd_sync(hfd, NG_HCI_OPCODE(NG_HCI_OGF_HC_BASEBAND,
		    NG_HCI_OCF_WRITE_SCAN_ENABLE), &zero, 1, rp, 1);
	if (ssp != 1)
		(void)hci_cmd_sync(hfd, NG_HCI_OPCODE(NG_HCI_OGF_HC_BASEBAND,
		    NG_HCI_OCF_WRITE_SIMPLE_PAIRING), &one, 1, rp, 1);
	if (sc != 1)
		(void)hci_cmd_sync(hfd, NG_HCI_OPCODE(NG_HCI_OGF_HC_BASEBAND,
		    NG_HCI_OCF_WRITE_SECURE_CONNECTIONS_HOST_SUPPORT),
		    &one, 1, rp, 1);
	if (orig_scan != 0)
		(void)hci_cmd_sync(hfd, NG_HCI_OPCODE(NG_HCI_OGF_HC_BASEBAND,
		    NG_HCI_OCF_WRITE_SCAN_ENABLE), &orig_scan, 1, rp, 1);
}

static int
wait_hci_event(int hfd, uint8_t want_evt, uint16_t handle, uint8_t *out_status,
    uint8_t *out_enc)
{
	struct timespec start, now;

	clock_gettime(CLOCK_MONOTONIC, &start);
	while (g_state.running) {
		uint8_t buf[258];
		ng_hci_event_pkt_t *hdr;
		ssize_t n;

		clock_gettime(CLOCK_MONOTONIC, &now);
		if (now.tv_sec - start.tv_sec >= 5)
			return (-1);

		n = bt_devrecv(hfd, buf, sizeof(buf), 1);
		if (n < 0) {
			if (errno == ETIMEDOUT || errno == EINTR)
				continue;
			return (-1);
		}
		if ((size_t)n < sizeof(*hdr))
			continue;
		hdr = (ng_hci_event_pkt_t *)buf;
		if (hdr->type != NG_HCI_EVENT_PKT)
			continue;

		if (hdr->event == NG_HCI_EVENT_COMMAND_STATUS) {
			ng_hci_command_status_ep *ep =
			    (ng_hci_command_status_ep *)(hdr + 1);
			if (ep->status != 0) {
				bthfpd_log(0,
				    "HCI cmd %#x status=%#x\n",
				    le16toh(ep->opcode), ep->status);
				*out_status = ep->status;
				return (-1);
			}
		} else if (hdr->event == NG_HCI_EVENT_DISCON_COMPL) {
			ng_hci_discon_compl_ep *ep =
			    (ng_hci_discon_compl_ep *)(hdr + 1);
			if (le16toh(ep->con_handle) == handle)
				return (-1);
		} else if (hdr->event == want_evt &&
		    want_evt == NG_HCI_EVENT_AUTH_COMPL) {
			ng_hci_auth_compl_ep *ep =
			    (ng_hci_auth_compl_ep *)(hdr + 1);
			if (le16toh(ep->con_handle) == handle) {
				*out_status = ep->status;
				return (0);
			}
		} else if (hdr->event == want_evt &&
		    want_evt == NG_HCI_EVENT_ENCRYPTION_CHANGE) {
			ng_hci_encryption_change_ep *ep =
			    (ng_hci_encryption_change_ep *)(hdr + 1);
			if (le16toh(ep->con_handle) == handle) {
				*out_status = ep->status;
				if (out_enc != NULL)
					*out_enc = ep->encryption_enable;
				return (0);
			}
		}
	}
	return (-1);
}

static int
find_open_acl_con(int hfd, const bdaddr_t *remote, ng_hci_node_con_ep *out)
{
	struct ng_btsocket_hci_raw_con_list cl;
	ng_hci_node_con_ep cons[16];
	uint32_t j;

	memset(&cl, 0, sizeof(cl));
	cl.num_connections = 16;
	cl.connections = cons;
	if (ioctl(hfd, SIOC_HCI_RAW_NODE_GET_CON_LIST, &cl) < 0)
		return (0);

	for (j = 0; j < cl.num_connections; j++) {
		if (cons[j].link_type == NG_HCI_LINK_ACL &&
		    cons[j].state == NG_HCI_CON_OPEN &&
		    memcmp(&cons[j].bdaddr, remote, sizeof(cons[j].bdaddr)) == 0) {
			*out = cons[j];
			return (1);
		}
	}
	return (0);
}

static int
ensure_acl_encrypted(struct bthfpd_state *st, int *hold_fd_out)
{
	struct bt_devfilter flt;
	struct sockaddr_l2cap l2sa;
	ng_hci_node_con_ep found;
	int hfd, hold_fd = -1, have_con = 0;

	if (hold_fd_out != NULL)
		*hold_fd_out = -1;

	hfd = bt_devopen(st->cfg.hci_node);
	if (hfd < 0)
		return (-1);

	ensure_ssp_enabled(hfd);

	memset(&found, 0, sizeof(found));
	have_con = find_open_acl_con(hfd, &st->cfg.remote_bdaddr, &found);
	if (have_con && found.encryption_mode != NG_HCI_ENCRYPTION_MODE_NONE) {
		bt_devclose(hfd);
		return (0);
	}

	hold_fd = socket(PF_BLUETOOTH, SOCK_SEQPACKET | SOCK_NONBLOCK,
	    BLUETOOTH_PROTO_L2CAP);
	if (hold_fd < 0) {
		bt_devclose(hfd);
		return (-1);
	}

	memset(&l2sa, 0, sizeof(l2sa));
	l2sa.l2cap_len = sizeof(l2sa);
	l2sa.l2cap_family = AF_BLUETOOTH;
	memcpy(&l2sa.l2cap_bdaddr, &st->local_bdaddr,
	    sizeof(l2sa.l2cap_bdaddr));
	if (bind(hold_fd, (struct sockaddr *)&l2sa, sizeof(l2sa)) < 0) {
		close(hold_fd);
		bt_devclose(hfd);
		return (-1);
	}

	memset(&l2sa, 0, sizeof(l2sa));
	l2sa.l2cap_len = sizeof(l2sa);
	l2sa.l2cap_family = AF_BLUETOOTH;
	memcpy(&l2sa.l2cap_bdaddr, &st->cfg.remote_bdaddr,
	    sizeof(l2sa.l2cap_bdaddr));
	l2sa.l2cap_psm = htole16(NG_L2CAP_PSM_SDP);
	if (connect(hold_fd, (struct sockaddr *)&l2sa, sizeof(l2sa)) < 0 &&
	    errno != EINPROGRESS) {
		close(hold_fd);
		bt_devclose(hfd);
		return (-1);
	}

	if (!have_con) {
		struct bt_devfilter con_flt, old_flt;
		bool have_old_flt = false;
		struct timespec start, now;

		memset(&con_flt, 0, sizeof(con_flt));
		bt_devfilter_pkt_set(&con_flt, NG_HCI_EVENT_PKT);
		bt_devfilter_evt_set(&con_flt, NG_HCI_EVENT_CON_COMPL);
		bt_devfilter_evt_set(&con_flt, NG_HCI_EVENT_DISCON_COMPL);
		if (bt_devfilter(hfd, &con_flt, &old_flt) == 0)
			have_old_flt = true;

		clock_gettime(CLOCK_MONOTONIC, &start);
		while (st->running) {
			struct pollfd pfds[2];
			long elapsed_us, rem_us;
			int wait_ms, pr;

			have_con = find_open_acl_con(hfd,
			    &st->cfg.remote_bdaddr, &found);
			if (have_con)
				break;

			clock_gettime(CLOCK_MONOTONIC, &now);
			elapsed_us = timespec_diff_us(&now, &start);
			rem_us = 6000000L - elapsed_us;
			if (rem_us <= 0L)
				break;
			wait_ms = (int)((rem_us + 999L) / 1000L);
			if (wait_ms > 500)
				wait_ms = 500;

			pfds[0].fd = hold_fd;
			pfds[0].events = POLLOUT;
			pfds[0].revents = 0;
			pfds[1].fd = hfd;
			pfds[1].events = POLLIN;
			pfds[1].revents = 0;

			pr = poll(pfds, 2, wait_ms);
			if (pr < 0) {
				if (errno == EINTR)
					continue;
				break;
			}
			if ((pfds[1].revents & POLLIN) != 0) {
				uint8_t evt_buf[258];

				(void)bt_devrecv(hfd, evt_buf,
				    sizeof(evt_buf), 0);
			}
			if ((pfds[0].revents &
			    (POLLERR | POLLHUP | POLLNVAL)) != 0) {
				have_con = find_open_acl_con(hfd,
				    &st->cfg.remote_bdaddr, &found);
				break;
			}
		}

		if (have_old_flt)
			(void)bt_devfilter(hfd, &old_flt, NULL);
	}

	if (!have_con) {
		bthfpd_log(1, "ACL connection not open for security setup\n");
		close(hold_fd);
		bt_devclose(hfd);
		return (-1);
	}

	if (found.encryption_mode == NG_HCI_ENCRYPTION_MODE_NONE) {
		ng_hci_auth_req_cp acp;
		ng_hci_set_con_encryption_cp ecp;
		uint8_t status = 0, enc = 0;

		memset(&flt, 0, sizeof(flt));
		bt_devfilter_pkt_set(&flt, NG_HCI_EVENT_PKT);
		bt_devfilter_evt_set(&flt, NG_HCI_EVENT_COMMAND_STATUS);
		bt_devfilter_evt_set(&flt, NG_HCI_EVENT_AUTH_COMPL);
		bt_devfilter_evt_set(&flt, NG_HCI_EVENT_ENCRYPTION_CHANGE);
		bt_devfilter_evt_set(&flt, NG_HCI_EVENT_DISCON_COMPL);
		if (bt_devfilter(hfd, &flt, NULL) < 0) {
			close(hold_fd);
			bt_devclose(hfd);
			return (-1);
		}

		acp.con_handle = htole16(found.con_handle);
		if (bt_devsend(hfd, NG_HCI_OPCODE(NG_HCI_OGF_LINK_CONTROL,
		    NG_HCI_OCF_AUTH_REQ), &acp, sizeof(acp)) < 0 ||
		    wait_hci_event(hfd, NG_HCI_EVENT_AUTH_COMPL,
		    found.con_handle, &status, NULL) < 0 || status != 0) {
			bthfpd_log(0,
			    "ACL Authentication_Requested failed: status=%#x\n",
			    status);
			close(hold_fd);
			bt_devclose(hfd);
			return (-1);
		}

		ecp.con_handle = htole16(found.con_handle);
		ecp.encryption_enable = 1;
		if (bt_devsend(hfd, NG_HCI_OPCODE(NG_HCI_OGF_LINK_CONTROL,
		    NG_HCI_OCF_SET_CON_ENCRYPTION), &ecp, sizeof(ecp)) < 0 ||
		    wait_hci_event(hfd, NG_HCI_EVENT_ENCRYPTION_CHANGE,
		    found.con_handle, &status, &enc) < 0 ||
		    status != 0 || enc == 0) {
			bthfpd_log(0,
			    "ACL Set_Connection_Encryption failed: status=%#x enc=%u\n",
			    status, enc);
			close(hold_fd);
			bt_devclose(hfd);
			return (-1);
		}
		bthfpd_log(0, "ACL authenticated and encrypted (handle=%#x)\n",
		    found.con_handle);
	}

	bt_devclose(hfd);
	if (hold_fd_out != NULL)
		*hold_fd_out = hold_fd;
	else
		close(hold_fd);
	return (0);
}

static int
connect_rfcomm(const bdaddr_t *local, const bdaddr_t *remote, uint8_t chan)
{
	struct sockaddr_rfcomm sa;
	int fd;

	fd = socket(PF_BLUETOOTH, SOCK_STREAM, BLUETOOTH_PROTO_RFCOMM);
	if (fd < 0)
		return (-1);

	memset(&sa, 0, sizeof(sa));
	sa.rfcomm_len = sizeof(sa);
	sa.rfcomm_family = AF_BLUETOOTH;
	memcpy(&sa.rfcomm_bdaddr, local, sizeof(sa.rfcomm_bdaddr));
	if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
		close(fd);
		return (-1);
	}

	memset(&sa, 0, sizeof(sa));
	sa.rfcomm_len = sizeof(sa);
	sa.rfcomm_family = AF_BLUETOOTH;
	memcpy(&sa.rfcomm_bdaddr, remote, sizeof(sa.rfcomm_bdaddr));
	sa.rfcomm_channel = chan;

	if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
		close(fd);
		return (-1);
	}
	return (fd);
}

static void
send_vol_sync(int rfd, int vgs, int vgm)
{
	char vbuf[32];
	int vlen;

	vlen = bthfpd_at_format_vgs(vbuf, sizeof(vbuf), vgs);
	if (vlen > 0) {
		bthfpd_log(1, "TX AT: +VGS: %d\n", vgs);
		write_all(rfd, vbuf, (size_t)vlen);
	}
	vlen = bthfpd_at_format_vgm(vbuf, sizeof(vbuf), vgm);
	if (vlen > 0) {
		bthfpd_log(1, "TX AT: +VGM: %d\n", vgm);
		write_all(rfd, vbuf, (size_t)vlen);
	}
}

static void
run_rfcomm_session(struct bthfpd_state *st, int rfd)
{
	char linebuf[512];
	size_t linelen = 0;
	bool sent_initial_vol = false;
	bool boosted_low_vgs = false;

	st->rfcomm_fd = rfd;
	while (st->running) {
		struct pollfd pfds[2];
		nfds_t nfds = 1;
		char ch;
		ssize_t n;
		int r;

		pfds[0].fd = rfd;
		pfds[0].events = POLLIN;
		pfds[0].revents = 0;
		if (st->rfcomm_wakeup_pipe[0] >= 0) {
			pfds[1].fd = st->rfcomm_wakeup_pipe[0];
			pfds[1].events = POLLIN;
			pfds[1].revents = 0;
			nfds = 2;
		}
		r = poll(pfds, nfds, -1);
		if (r < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (nfds > 1 && (pfds[1].revents & POLLIN) != 0) {
			drain_wakeup_pipe(st->rfcomm_wakeup_pipe[0]);
			continue;
		}
		if ((pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0)
			break;
		if ((pfds[0].revents & POLLIN) == 0)
			continue;

		n = read(rfd, &ch, 1);
		if (n <= 0)
			break;

		if (ch == '\r' || ch == '\n') {
			struct bthfpd_at_reply rep;

			if (linelen == 0)
				continue;
			linebuf[linelen] = '\0';
			bthfpd_log(1, "RX AT: %s\n", linebuf);

			pthread_mutex_lock(&st->lock);
			bthfpd_at_process_line(st, linebuf, &rep);
			pthread_mutex_unlock(&st->lock);

			if (rep.len > 0) {
				bthfpd_log(1, "TX AT: %s", rep.buf);
				if (write_all(rfd, rep.buf, rep.len) < 0)
					break;
			}
			if (rep.request_bcs) {
				char bcs[32];
				int blen = bthfpd_at_format_bcs(bcs, sizeof(bcs),
				    rep.bcs_codec);
				if (blen > 0) {
					bthfpd_log(0, "TX AT: +BCS: %d\n",
					    rep.bcs_codec);
					write_all(rfd, bcs, (size_t)blen);
				}
			}
			if (rep.bcs_accepted || rep.start_sco_direct) {
				pthread_mutex_lock(&st->lock);
				st->sco_want = true;
				pthread_cond_broadcast(&st->sco_cv);
				pthread_mutex_unlock(&st->lock);
			}
			if (st->slc_ready) {
				if (!sent_initial_vol) {
					sent_initial_vol = true;
					send_vol_sync(rfd, 13, 15);
				} else if (!boosted_low_vgs &&
				    strncmp(linebuf, "AT+VGS=", 7) == 0 &&
				    st->ag_vgs < 10) {
					boosted_low_vgs = true;
					send_vol_sync(rfd, 13, 15);
				}
				pthread_mutex_lock(&st->lock);
				pthread_cond_broadcast(&st->sco_cv);
				pthread_mutex_unlock(&st->lock);
			}
			linelen = 0;
		} else if (linelen + 1 < sizeof(linebuf)) {
			linebuf[linelen++] = ch;
		}
	}

	pthread_mutex_lock(&st->lock);
	st->rfcomm_fd = -1;
	st->slc_ready = false;
	st->bcs_confirmed = 0;
	pthread_cond_broadcast(&st->sco_cv);
	pthread_mutex_unlock(&st->lock);
}

static void
ctrl_send_reply(struct bthfpd_state *st, const char *msg)
{
	size_t len, done = 0U;

	if (st->ctrl_fd < 0 || msg == NULL)
		return;
	len = strlen(msg);
	while (done < len) {
		ssize_t w = write(st->ctrl_fd, msg + done, len - done);

		if (w < 0) {
			if (errno == EINTR)
				continue;
			if (errno == EAGAIN || errno == EWOULDBLOCK) {
				struct pollfd pfd = { st->ctrl_fd, POLLOUT, 0 };

				if (poll(&pfd, 1, 200) <= 0) {
					close(st->ctrl_fd);
					st->ctrl_fd = -1;
					return;
				}
				continue;
			}
			close(st->ctrl_fd);
			st->ctrl_fd = -1;
			return;
		}
		if (w == 0) {
			close(st->ctrl_fd);
			st->ctrl_fd = -1;
			return;
		}
		done += (size_t)w;
	}
}

static void
ctrl_handle_line(struct bthfpd_state *st, const char *line)
{
	if (strcmp(line, "SUSPEND") == 0) {
		struct timespec deadline;

		pthread_mutex_lock(&st->audio_mtx);
		st->paused = true;
		st->tx_ring.head = st->tx_ring.tail = st->tx_ring.count = 0;
		st->rx_ring.head = st->rx_ring.tail = st->rx_ring.count = 0;
		st->poll_rx_armed = false;
		st->poll_tx_armed = false;
		pthread_cond_broadcast(&st->audio_cv);
		pthread_mutex_unlock(&st->audio_mtx);
		cuse_poll_wakeup();

		pthread_mutex_lock(&st->lock);
		st->sco_want = false;
		pthread_cond_broadcast(&st->sco_cv);
		bthfpd_wakeup_sco(st);
		clock_gettime(st->sco_cv_clock, &deadline);
		deadline.tv_sec += 3;
		while (st->running && st->sco_active) {
			if (pthread_cond_timedwait(&st->sco_cv, &st->lock,
			    &deadline) == ETIMEDOUT)
				break;
		}
		pthread_mutex_unlock(&st->lock);
		ctrl_send_reply(st, "OK\n");
	} else if (strcmp(line, "RESUME") == 0) {
		pthread_mutex_lock(&st->audio_mtx);
		st->paused = false;
		st->poll_rx_armed = false;
		st->poll_tx_armed = false;
		pthread_cond_broadcast(&st->audio_cv);
		pthread_mutex_unlock(&st->audio_mtx);
		cuse_poll_wakeup();

		pthread_mutex_lock(&st->lock);
		if (st->open_clients > 0 || st->cfg.keep_open)
			st->sco_want = true;
		pthread_cond_broadcast(&st->sco_cv);
		pthread_mutex_unlock(&st->lock);
		bthfpd_wakeup_sco(st);
		ctrl_send_reply(st, "OK\n");
	} else if (strncmp(line, "CODEC", 5) == 0 &&
	    (line[5] == ' ' || line[5] == '\t')) {
		const char *p = line + 6;
		int req = 0;

		while (*p == ' ' || *p == '\t')
			p++;
		if (strncmp(p, "msbc", 4) == 0 &&
		    (p[4] == '\0' || p[4] == ' ' || p[4] == '\t'))
			req = HFP_CODEC_MSBC;
		else if (strncmp(p, "cvsd", 4) == 0 &&
		    (p[4] == '\0' || p[4] == ' ' || p[4] == '\t'))
			req = HFP_CODEC_CVSD;

		if (req == 0) {
			ctrl_send_reply(st, "ERR invalid\n");
		} else {
			g_codec_switch_req = req;
			pthread_mutex_lock(&st->lock);
			pthread_cond_broadcast(&st->sco_cv);
			pthread_mutex_unlock(&st->lock);
			bthfpd_wakeup_sco(st);
			ctrl_send_reply(st, "OK\n");
		}
	} else if (line[0] != '\0') {
		ctrl_send_reply(st, "ERR unknown\n");
	}
}

static void *
ctrl_thread_fn(void *arg)
{
	struct bthfpd_state *st = arg;

	while (st->running && st->ctrl_fd >= 0) {
		struct pollfd pfds[2];
		nfds_t nfds = 1;
		int r;

		pfds[0].fd = st->ctrl_fd;
		pfds[0].events = POLLIN;
		pfds[0].revents = 0;
		if (st->ctrl_wakeup_pipe[0] >= 0) {
			pfds[1].fd = st->ctrl_wakeup_pipe[0];
			pfds[1].events = POLLIN;
			pfds[1].revents = 0;
			nfds = 2;
		}
		r = poll(pfds, nfds, -1);
		if (r < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (nfds > 1 && (pfds[1].revents & POLLIN) != 0)
			drain_wakeup_pipe(st->ctrl_wakeup_pipe[0]);
		if ((pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0 &&
		    (pfds[0].revents & POLLIN) == 0)
			break;
		if ((pfds[0].revents & POLLIN) == 0)
			continue;

		for (;;) {
			ssize_t n;

			if (st->ctrl_len >= sizeof(st->ctrl_buf)) {
				st->ctrl_len = 0U;
				ctrl_send_reply(st, "ERR line_too_long\n");
				break;
			}
			n = read(st->ctrl_fd, st->ctrl_buf + st->ctrl_len,
			    sizeof(st->ctrl_buf) - st->ctrl_len);
			if (n < 0) {
				if (errno == EINTR)
					continue;
				if (errno == EAGAIN || errno == EWOULDBLOCK)
					break;
				goto done;
			}
			if (n == 0)
				goto done;
			st->ctrl_len += (size_t)n;

			for (;;) {
				char *nl = memchr(st->ctrl_buf, '\n',
				    st->ctrl_len);
				char line[256];
				size_t line_bytes, copy_len, rem;

				if (nl == NULL)
					break;
				line_bytes = (size_t)(nl - st->ctrl_buf);
				copy_len = line_bytes;
				while (copy_len > 0U &&
				    st->ctrl_buf[copy_len - 1U] == '\r')
					copy_len--;
				if (copy_len >= sizeof(line))
					copy_len = sizeof(line) - 1U;
				if (copy_len > 0U)
					memcpy(line, st->ctrl_buf, copy_len);
				line[copy_len] = '\0';
				rem = st->ctrl_len - (line_bytes + 1U);
				if (rem > 0U)
					memmove(st->ctrl_buf,
					    st->ctrl_buf + line_bytes + 1U,
					    rem);
				st->ctrl_len = rem;
				ctrl_handle_line(st, line);
				if (st->ctrl_fd < 0 || !st->running)
					goto done;
			}
		}
	}

done:
	if (st->ctrl_fd >= 0) {
		close(st->ctrl_fd);
		st->ctrl_fd = -1;
	}
	pthread_mutex_lock(&st->audio_mtx);
	if (st->paused) {
		st->paused = false;
		st->poll_rx_armed = false;
		st->poll_tx_armed = false;
		pthread_cond_broadcast(&st->audio_cv);
	}
	pthread_mutex_unlock(&st->audio_mtx);
	cuse_poll_wakeup();
	return (NULL);
}

static int
init_wakeup_pipe(int pfd[2])
{
	pfd[0] = -1;
	pfd[1] = -1;
	if (pipe(pfd) < 0)
		return (-1);
	for (int i = 0; i < 2; i++) {
		int fd_fl = fcntl(pfd[i], F_GETFD, 0);
		if (fd_fl >= 0)
			(void)fcntl(pfd[i], F_SETFD, fd_fl | FD_CLOEXEC);
		int fl = fcntl(pfd[i], F_GETFL, 0);
		if (fl >= 0)
			(void)fcntl(pfd[i], F_SETFL, fl | O_NONBLOCK);
	}
	return (0);
}

static void
close_wakeup_pipe(int pfd[2])
{
	for (int i = 0; i < 2; i++) {
		if (pfd[i] >= 0) {
			close(pfd[i]);
			pfd[i] = -1;
		}
	}
}

static void
init_ctrl_channel(struct bthfpd_state *st)
{
	int fd = st->cfg.ctrl_fd;

	if (fd < 0) {
		const char *env = getenv("BTHFPD_CTRL_FD");
		if (env != NULL && env[0] != '\0') {
			char *endp = NULL;
			long v = strtol(env, &endp, 10);
			if (endp != env && *endp == '\0' && v >= 0 && v <= 1024)
				fd = (int)v;
		}
	}
	if (fd < 0)
		return;
	int fl = fcntl(fd, F_GETFL, 0);
	if (fl >= 0)
		(void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);
	st->ctrl_fd = fd;
}

static void
usage(void)
{

	fprintf(stderr,
	    "usage: bthfpd -d bdaddr [-u hci_node] [-b ubt_node] "
	    "[-p auto|hfp|hsp]\n"
	    "              [-c auto|msbc|cvsd] [-n dsp_name] [-C ctrl_fd] "
	    "[-k] [-f] [-v] [-N]\n");
	exit(1);
}

int
main(int argc, char **argv)
{
	pthread_t sco_tid, ctrl_tid;
	pthread_condattr_t cattr;
	bool ctrl_thread_started = false;
	int ch, has_addr = 0;

	memset(&g_state, 0, sizeof(g_state));
	g_state.rfcomm_fd = -1;
	g_state.sco_fd = -1;
	g_state.ctrl_fd = -1;
	g_state.cfg.ctrl_fd = -1;
	g_state.sco_wakeup_pipe[0] = -1;
	g_state.sco_wakeup_pipe[1] = -1;
	g_state.rfcomm_wakeup_pipe[0] = -1;
	g_state.rfcomm_wakeup_pipe[1] = -1;
	g_state.ctrl_wakeup_pipe[0] = -1;
	g_state.ctrl_wakeup_pipe[1] = -1;
	g_state.sco_cv_clock = CLOCK_REALTIME;
	g_state.audio_cv_clock = CLOCK_REALTIME;
	g_state.running = 1;
	atomic_init(&g_state.play_vol_pct, 100);
	atomic_init(&g_state.rec_vol_pct, 100);
	atomic_init(&g_state.mixer_mod_cnt, 0);
	strlcpy(g_state.cfg.hci_node, "ubt0hci", sizeof(g_state.cfg.hci_node));
	strlcpy(g_state.cfg.ubt_node, "ubt0", sizeof(g_state.cfg.ubt_node));
	strlcpy(g_state.cfg.dsp_name, "dsp.bthfp",
	    sizeof(g_state.cfg.dsp_name));
	g_state.cfg.profile_mode = BTHFPD_PROFILE_AUTO;
	g_state.cfg.codec_pref = BTHFPD_CODEC_AUTO;

	while ((ch = getopt(argc, argv, "d:u:b:p:c:n:C:kfvN")) != -1) {
		switch (ch) {
		case 'd':
			if (!bt_aton(optarg, &g_state.cfg.remote_bdaddr))
				errx(1, "invalid bdaddr: %s", optarg);
			has_addr = 1;
			break;
		case 'u':
			strlcpy(g_state.cfg.hci_node, optarg,
			    sizeof(g_state.cfg.hci_node));
			break;
		case 'b':
			strlcpy(g_state.cfg.ubt_node, optarg,
			    sizeof(g_state.cfg.ubt_node));
			break;
		case 'p':
			if (strcmp(optarg, "auto") == 0)
				g_state.cfg.profile_mode = BTHFPD_PROFILE_AUTO;
			else if (strcmp(optarg, "hfp") == 0)
				g_state.cfg.profile_mode = BTHFPD_PROFILE_HFP;
			else if (strcmp(optarg, "hsp") == 0)
				g_state.cfg.profile_mode = BTHFPD_PROFILE_HSP;
			else
				usage();
			break;
		case 'c':
			if (strcmp(optarg, "auto") == 0)
				g_state.cfg.codec_pref = BTHFPD_CODEC_AUTO;
			else if (strcmp(optarg, "msbc") == 0)
				g_state.cfg.codec_pref = BTHFPD_CODEC_MSBC;
			else if (strcmp(optarg, "cvsd") == 0)
				g_state.cfg.codec_pref = BTHFPD_CODEC_CVSD;
			else
				usage();
			break;
		case 'n':
			strlcpy(g_state.cfg.dsp_name, optarg,
			    sizeof(g_state.cfg.dsp_name));
			break;
		case 'C': {
			char *endp = NULL;
			long v = strtol(optarg, &endp, 10);
			if (endp == optarg || *endp != '\0' || v < 0 || v > 1024)
				errx(1, "invalid ctrl fd: %s", optarg);
			g_state.cfg.ctrl_fd = (int)v;
			break;
		}
		case 'k':
			g_state.cfg.keep_open = true;
			g_state.sco_want = true;
			break;
		case 'f':
			g_state.cfg.foreground = true;
			break;
		case 'v':
			g_state.cfg.verbose = true;
			break;
		case 'N':
			g_state.cfg.no_dsp = true;
			break;
		default:
			usage();
		}
	}
	if (!has_addr)
		usage();

	if (bt_devaddr(g_state.cfg.hci_node, &g_state.local_bdaddr) < 0)
		err(1, "bt_devaddr(%s)", g_state.cfg.hci_node);

	pthread_mutex_init(&g_state.lock, NULL);
	if (pthread_condattr_init(&cattr) == 0) {
		if (pthread_condattr_setclock(&cattr, CLOCK_MONOTONIC) == 0) {
			g_state.sco_cv_clock = CLOCK_MONOTONIC;
			g_state.audio_cv_clock = CLOCK_MONOTONIC;
		}
		pthread_cond_init(&g_state.sco_cv, &cattr);
		pthread_cond_init(&g_state.audio_cv, &cattr);
		pthread_condattr_destroy(&cattr);
	} else {
		pthread_cond_init(&g_state.sco_cv, NULL);
		pthread_cond_init(&g_state.audio_cv, NULL);
	}
	pthread_mutex_init(&g_state.audio_mtx, NULL);
	(void)init_wakeup_pipe(g_state.sco_wakeup_pipe);
	(void)init_wakeup_pipe(g_state.rfcomm_wakeup_pipe);
	(void)init_wakeup_pipe(g_state.ctrl_wakeup_pipe);

	if (!g_state.cfg.foreground) {
		if (daemon(0, 0) < 0)
			err(1, "daemon");
	}

	struct sigaction sa;

	memset(&sa, 0, sizeof(sa));
	sigemptyset(&sa.sa_mask);
	sa.sa_handler = on_signal;
	sa.sa_flags = 0;
	if (sigaction(SIGINT, &sa, NULL) < 0)
		err(1, "sigaction(SIGINT)");
	if (sigaction(SIGTERM, &sa, NULL) < 0)
		err(1, "sigaction(SIGTERM)");
	signal(SIGUSR1, on_codec_signal);
	signal(SIGUSR2, on_codec_signal);
	signal(SIGPIPE, SIG_IGN);

	if (bthfpd_audio_init(&g_state) < 0)
		return (1);

	init_ctrl_channel(&g_state);
	if (g_state.ctrl_fd >= 0) {
		ctrl_send_reply(&g_state, "READY\n");
		if (g_state.ctrl_fd >= 0 &&
		    pthread_create(&ctrl_tid, NULL, ctrl_thread_fn,
		    &g_state) == 0)
			ctrl_thread_started = true;
	}

	if (pthread_create(&sco_tid, NULL, sco_thread_fn, &g_state) != 0)
		err(1, "pthread_create(sco)");

	while (g_state.running) {
		uint8_t hfp_ch = 0, hsp_ch = 0, target_ch = 0;
		int profile = BTHFPD_PROFILE_HFP;
		int hold_fd = -1;
		int rfd;

		if (bthfpd_sdp_discover(&g_state.local_bdaddr,
		    &g_state.cfg.remote_bdaddr, &hfp_ch, &hsp_ch) < 0) {
			bthfpd_log(1, "SDP discovery failed, retrying...\n");
			sleep_interruptible(&g_state, 2);
			continue;
		}

		bthfpd_log(0, "SDP discovered: HFP ch=%u, HSP ch=%u\n",
		    hfp_ch, hsp_ch);

		if (g_state.cfg.profile_mode == BTHFPD_PROFILE_HSP) {
			if (hsp_ch != 0) {
				profile = BTHFPD_PROFILE_HSP;
				target_ch = hsp_ch;
			} else if (hfp_ch != 0) {
				bthfpd_log(0,
				    "HSP (0x1108) not advertised; falling back to HFP ch=%u in 8 kHz CVSD headset mode\n",
				    hfp_ch);
				profile = BTHFPD_PROFILE_HFP;
				target_ch = hfp_ch;
				g_state.cfg.codec_pref = BTHFPD_CODEC_CVSD;
			}
		} else if (g_state.cfg.profile_mode == BTHFPD_PROFILE_HFP) {
			profile = BTHFPD_PROFILE_HFP;
			target_ch = hfp_ch;
		} else if (hfp_ch != 0) {
			profile = BTHFPD_PROFILE_HFP;
			target_ch = hfp_ch;
		} else {
			profile = BTHFPD_PROFILE_HSP;
			target_ch = hsp_ch;
		}

		if (target_ch == 0) {
			bthfpd_log(0, "requested profile not found in SDP\n");
			sleep_interruptible(&g_state, 2);
			continue;
		}

		pthread_mutex_lock(&g_state.lock);
		bthfpd_at_init(&g_state, profile);
		pthread_mutex_unlock(&g_state.lock);

		if (ensure_acl_encrypted(&g_state, &hold_fd) < 0) {
			bthfpd_log(1, "ACL encryption setup failed, retrying...\n");
			sleep_interruptible(&g_state, 2);
			continue;
		}

		rfd = connect_rfcomm(&g_state.local_bdaddr,
		    &g_state.cfg.remote_bdaddr, target_ch);
		if (hold_fd >= 0)
			close(hold_fd);
		if (rfd < 0) {
			bthfpd_log(1, "RFCOMM connect(ch=%u) failed: %s\n",
			    target_ch, strerror(errno));
			sleep_interruptible(&g_state, 2);
			continue;
		}

		bthfpd_log(0, "RFCOMM connected (%s ch=%u)\n",
		    (profile == BTHFPD_PROFILE_HFP) ? "HFP" : "HSP",
		    target_ch);
		if (profile == BTHFPD_PROFILE_HSP) {
			pthread_mutex_lock(&g_state.lock);
			pthread_cond_broadcast(&g_state.sco_cv);
			pthread_mutex_unlock(&g_state.lock);
		}

		run_rfcomm_session(&g_state, rfd);
		close(rfd);
		bthfpd_log(0, "RFCOMM disconnected\n");
		if (g_state.running)
			sleep_interruptible(&g_state, 1);
	}

	pthread_mutex_lock(&g_state.lock);
	pthread_cond_broadcast(&g_state.sco_cv);
	pthread_mutex_unlock(&g_state.lock);
	bthfpd_wakeup_all(&g_state);

	pthread_join(sco_tid, NULL);
	if (ctrl_thread_started)
		pthread_join(ctrl_tid, NULL);
	if (g_state.ctrl_fd >= 0) {
		close(g_state.ctrl_fd);
		g_state.ctrl_fd = -1;
	}
	bthfpd_audio_shutdown(&g_state);
	close_wakeup_pipe(g_state.ctrl_wakeup_pipe);
	close_wakeup_pipe(g_state.rfcomm_wakeup_pipe);
	close_wakeup_pipe(g_state.sco_wakeup_pipe);
	pthread_cond_destroy(&g_state.audio_cv);
	pthread_mutex_destroy(&g_state.audio_mtx);
	pthread_cond_destroy(&g_state.sco_cv);
	pthread_mutex_destroy(&g_state.lock);
	return (0);
}
