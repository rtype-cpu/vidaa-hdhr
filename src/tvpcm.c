/*
 * tvpcm: sound for the TV graphics helper (tvgpu-helper), with its timing.
 *
 * In the direct display mode of the live TV relay the helper plays the sound itself and times the
 * pictures against it, so it needs to know when each piece of sound belongs. A plain raw sound stream
 * carries no times. This output format writes each packet as
 *
 *     8 bytes   time of the packet's first sample, in microseconds (little-endian, signed)
 *     4 bytes   number of bytes of sound that follow
 *     n bytes   the sound (for the helper: 16-bit little-endian, stereo, 48000 a second)
 *
 * Use with -c:a pcm_s16le -ar 48000 -ac 2 -f tvpcm.
 *
 * This file is offered under the same licence as FFmpeg (LGPL 2.1 or later).
 */
#include "libavutil/intreadwrite.h"
#include "libavutil/mathematics.h"
#include "avformat.h"
#include "mux.h"

static int tvpcm_write_packet(AVFormatContext *s, AVPacket *pkt)
{
    AVStream *st = s->streams[pkt->stream_index];
    int64_t us = pkt->pts == AV_NOPTS_VALUE ? INT64_MIN : av_rescale_q(pkt->pts, st->time_base, AV_TIME_BASE_Q);
    avio_wl64(s->pb, us);
    avio_wl32(s->pb, pkt->size);
    avio_write(s->pb, pkt->data, pkt->size);
    avio_flush(s->pb);
    return 0;
}

const FFOutputFormat ff_tvpcm_muxer = {
    .p.name        = "tvpcm",
    .p.long_name   = NULL_IF_CONFIG_SMALL("timed raw sound for the TV graphics helper"),
    .p.audio_codec = AV_CODEC_ID_PCM_S16LE,
    .p.video_codec = AV_CODEC_ID_NONE,
    .write_packet  = tvpcm_write_packet,
    .p.flags       = AVFMT_TS_NONSTRICT | AVFMT_NODIMENSIONS,   /* compressed pictures are passed on before their size is known */
};
