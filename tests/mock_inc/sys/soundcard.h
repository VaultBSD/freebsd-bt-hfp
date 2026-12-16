/*-
 * SPDX-License-Identifier: BSD-2-Clause
 * Host mock header for non-FreeBSD CI unit tests.
 */

#ifndef _MOCK_SYS_SOUNDCARD_H_
#define _MOCK_SYS_SOUNDCARD_H_

#include <stddef.h>

#ifndef __unused
#define __unused	__attribute__((__unused__))
#endif

#ifndef nitems
#define nitems(x)	(sizeof(x) / sizeof((x)[0]))
#endif

#define IOC_VOID	0x20000000UL
#define IOC_OUT		0x40000000UL
#define IOC_IN		0x80000000UL
#define IOC_INOUT	(IOC_IN | IOC_OUT)
#define IOCPARM_SHIFT	13
#define IOCPARM_MASK	((1UL << IOCPARM_SHIFT) - 1UL)
#define IOCPARM_LEN(x)	(((unsigned long)(x) >> 16) & IOCPARM_MASK)
#define _IOC(inout, group, num, len) \
	((unsigned long)(inout) | (((unsigned long)(len) & IOCPARM_MASK) << 16) | \
	 ((unsigned long)(group) << 8) | (unsigned long)(num))
#define _IO(g, n)	_IOC(IOC_VOID, (g), (n), 0)
#define _IOR(g, n, t)	_IOC(IOC_OUT, (g), (n), sizeof(t))
#define _IOW(g, n, t)	_IOC(IOC_IN, (g), (n), sizeof(t))
#define _IOWR(g, n, t)	_IOC(IOC_INOUT, (g), (n), sizeof(t))

#define FIONBIO		_IOW('f', 126, int)

typedef struct audio_buf_info {
	int	fragments;
	int	fragstotal;
	int	fragsize;
	int	bytes;
} audio_buf_info;

typedef struct count_info {
	int	bytes;
	int	blocks;
	int	ptr;
} count_info;

typedef struct oss_audioinfo {
	int		dev;
	char		name[64];
	int		busy;
	int		pid;
	int		caps;
	int		iformats;
	int		oformats;
	int		magic;
	char		cmd[64];
	int		card_number;
	int		port_number;
	int		mixer_dev;
	int		legacy_device;
	int		enabled;
	int		flags;
	int		min_rate;
	int		max_rate;
	int		min_channels;
	int		max_channels;
	int		binding;
	int		rate_source;
	char		handle[32];
	unsigned int	nrates;
	unsigned int	rates[20];
	char		song_name[64];
	char		label[16];
	int		latency;
	char		devnode[32];
	int		next_play_engine;
	int		next_rec_engine;
} oss_audioinfo;

#define AFMT_QUERY		0x00000000
#define AFMT_S16_LE		0x00000010
#define AFMT_STEREO		0x10000000
#define AFMT_FULLDUPLEX		0x80000000

#define PCM_CAP_REALTIME	0x00000400
#define PCM_CAP_DUPLEX		0x00000800
#define PCM_CAP_VIRTUAL		0x00002000
#define PCM_CAP_INPUT		0x00004000
#define PCM_CAP_OUTPUT		0x00008000
#define PCM_CAP_TRIGGER		0x00010000

#define PCM_ENABLE_INPUT	0x00000001
#define PCM_ENABLE_OUTPUT	0x00000002

#define SNDCTL_DSP_RESET	_IO('P', 0)
#define SNDCTL_DSP_SYNC		_IO('P', 1)
#define SNDCTL_DSP_SPEED	_IOWR('P', 2, int)
#define SNDCTL_DSP_STEREO	_IOWR('P', 3, int)
#define SNDCTL_DSP_GETBLKSIZE	_IOWR('P', 4, int)
#define SNDCTL_DSP_SETFMT	_IOWR('P', 5, int)
#define SNDCTL_DSP_CHANNELS	_IOWR('P', 6, int)
#define SNDCTL_DSP_POST		_IO('P', 8)
#define SNDCTL_DSP_SETFRAGMENT	_IOWR('P', 10, int)
#define SNDCTL_DSP_GETFMTS	_IOR('P', 11, int)
#define SNDCTL_DSP_GETOSPACE	_IOR('P', 12, audio_buf_info)
#define SNDCTL_DSP_GETISPACE	_IOR('P', 13, audio_buf_info)
#define SNDCTL_DSP_NONBLOCK	_IO('P', 14)
#define SNDCTL_DSP_GETCAPS	_IOR('P', 15, int)
#define SNDCTL_DSP_GETTRIGGER	_IOR('P', 16, int)
#define SNDCTL_DSP_SETTRIGGER	_IOW('P', 16, int)
#define SNDCTL_DSP_GETIPTR	_IOR('P', 17, count_info)
#define SNDCTL_DSP_GETOPTR	_IOR('P', 18, count_info)
#define SNDCTL_DSP_SETDUPLEX	_IO('P', 22)
#define SNDCTL_DSP_GETODELAY	_IOR('P', 23, int)
#define SNDCTL_DSP_GETPLAYVOL	_IOR('P', 24, int)
#define SNDCTL_DSP_SETPLAYVOL	_IOWR('P', 24, int)
#define SNDCTL_DSP_GETRECVOL	_IOR('P', 25, int)
#define SNDCTL_DSP_SETRECVOL	_IOWR('P', 25, int)
#define SNDCTL_DSP_SETBLKSIZE	_IOWR('P', 26, int)
#define SNDCTL_DSP_COOKEDMODE	_IOW('P', 30, int)
#define SNDCTL_AUDIOINFO	_IOWR('X', 7, oss_audioinfo)

#define SOUND_PCM_READ_RATE	_IOR('P', 2, int)
#define SOUND_PCM_READ_CHANNELS	_IOR('P', 6, int)
#define SOUND_PCM_READ_BITS	_IOR('P', 5, int)

#define SOUND_VERSION		0x040000
#define OSS_GETVERSION		_IOR('M', 118, int)

typedef struct mixer_info {
	char	id[16];
	char	name[32];
	int	modify_counter;
	int	fillers[10];
} mixer_info;

#define SOUND_MIXER_VOLUME	0
#define SOUND_MIXER_PCM		4
#define SOUND_MIXER_MIC		7
#define SOUND_MIXER_IGAIN	12

#define SOUND_MASK_VOLUME	(1 << SOUND_MIXER_VOLUME)
#define SOUND_MASK_PCM		(1 << SOUND_MIXER_PCM)
#define SOUND_MASK_MIC		(1 << SOUND_MIXER_MIC)
#define SOUND_MASK_IGAIN	(1 << SOUND_MIXER_IGAIN)

#define SOUND_MIXER_INFO	_IOR('M', 101, mixer_info)
#define SOUND_MIXER_READ_VOLUME	_IOR('M', 0, int)
#define SOUND_MIXER_WRITE_VOLUME _IOWR('M', 0, int)
#define SOUND_MIXER_READ_PCM	_IOR('M', 4, int)
#define SOUND_MIXER_WRITE_PCM	_IOWR('M', 4, int)
#define SOUND_MIXER_READ_MIC	_IOR('M', 7, int)
#define SOUND_MIXER_WRITE_MIC	_IOWR('M', 7, int)
#define SOUND_MIXER_READ_IGAIN	_IOR('M', 12, int)
#define SOUND_MIXER_WRITE_IGAIN	_IOWR('M', 12, int)
#define SOUND_MIXER_READ_DEVMASK _IOR('M', 0xfe, int)
#define SOUND_MIXER_READ_RECMASK _IOR('M', 0xfd, int)
#define SOUND_MIXER_READ_RECSRC	_IOR('M', 0xff, int)
#define SOUND_MIXER_WRITE_RECSRC _IOWR('M', 0xff, int)
#define SOUND_MIXER_READ_STEREODEVS _IOR('M', 0xfb, int)
#define SOUND_MIXER_READ_CAPS	_IOR('M', 0xfc, int)

#endif /* !_MOCK_SYS_SOUNDCARD_H_ */
