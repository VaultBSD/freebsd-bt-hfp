/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vasyl
 * All rights reserved.
 */

#ifndef _BTHFPD_H_
#define _BTHFPD_H_

#include <sys/types.h>
#ifndef L2CAP_SOCKET_CHECKED
#define L2CAP_SOCKET_CHECKED 1
#endif
#include <bluetooth.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>

#include "dsp.h"
#include "msbc.h"
#include "sco.h"

#define BTHFPD_PROFILE_AUTO	0
#define BTHFPD_PROFILE_HFP	1
#define BTHFPD_PROFILE_HSP	2

#define BTHFPD_CODEC_AUTO	0
#define BTHFPD_CODEC_MSBC	1
#define BTHFPD_CODEC_CVSD	2

#define HFP_CODEC_CVSD		1
#define HFP_CODEC_MSBC		2

#define BTHFPD_PCM_RING_FRAMES	16384	/* ~1s at 16 kHz mono */

struct bthfpd_ring {
	int16_t		buf[BTHFPD_PCM_RING_FRAMES];
	uint32_t	head;
	uint32_t	tail;
	uint32_t	count;
};

struct bthfpd_config {
	bdaddr_t	remote_bdaddr;
	char		hci_node[32];
	char		ubt_node[32];
	char		dsp_name[64];
	int		profile_mode;
	int		codec_pref;
	bool		keep_open;
	bool		foreground;
	bool		verbose;
	bool		no_dsp;
};

struct cuse_dev;

struct bthfpd_state {
	struct bthfpd_config	cfg;
	bdaddr_t		local_bdaddr;
	int			rfcomm_fd;
	int			sco_fd;
	struct cuse_dev		*cdev;

	pthread_mutex_t		lock;
	pthread_cond_t		sco_cv;
	pthread_mutex_t		audio_mtx;

	volatile sig_atomic_t	running;

	int			active_profile;	/* HFP or HSP */
	int			active_codec;	/* HFP_CODEC_CVSD or _MSBC */
	uint32_t		hf_features;
	bool			codec_neg_enabled;
	bool			hf_supports_msbc;
	bool			slc_ready;
	bool			sco_active;
	bool			sco_want;
	int			open_clients;
	int			bcs_pending;
	int			bcs_confirmed;

	int			ag_vgs;		/* 0..15 */
	int			ag_vgm;		/* 0..15 */
	int			battery_pct;	/* -1 if unknown */

	struct bthfpd_ring	tx_ring;	/* DSP write -> BT air */
	struct bthfpd_ring	rx_ring;	/* BT air -> DSP read */

	struct msbc_enc		msbc_enc;
	struct msbc_dec		msbc_dec;
	struct bthfpd_dsp	rx_dsp;
};

void	bthfpd_log(int verbose_only, const char *fmt, ...) __printflike(2, 3);

/* sdp.c */
struct sdp_attr;

int	bthfpd_sdp_select_channel(const struct sdp_attr *values,
	    uint32_t nvalues, uint16_t service_uuid);
int	bthfpd_sdp_discover(const bdaddr_t *local, const bdaddr_t *remote,
	    uint8_t *hfp_chan, uint8_t *hsp_chan);

/* audio_cuse.c */
int	bthfpd_audio_init(struct bthfpd_state *st);
void	bthfpd_audio_shutdown(struct bthfpd_state *st);
void	bthfpd_ring_push(struct bthfpd_ring *r, const int16_t *samples,
	    size_t count);
size_t	bthfpd_ring_pop(struct bthfpd_ring *r, int16_t *samples, size_t count);

#endif /* !_BTHFPD_H_ */
