/*
 * avbench — software decode benchmark for the AU8000 player prototype.
 * Static libav 12.1 (Samsung OSS drop). Decodes the best video stream (and the
 * best audio stream, if any) of a file for a bounded time and reports:
 *   decode fps, colour-convert fps (to 1920x1080 BGRA, as the player would
 *   present it), audio decode load, peak RSS.
 * Usage: avbench FILE [seconds=20] [threads=4] [convert=1] [max_frames=0] [format]
 * Output: key=value lines, final "AVBENCH_RESULT ...". Exit 0 ok, 2 usage,
 * 3 open/probe failure, 4 no video stream/decoder.
 */
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
#include <libavutil/imgutils.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/resource.h>

static double now_s(void)
{
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: avbench FILE [seconds] [threads] [convert] [max_frames]\n"); return 2; }
    const char *path = argv[1];
    double limit = argc > 2 ? atof(argv[2]) : 20;
    int threads = argc > 3 ? atoi(argv[3]) : 4;
    int convert = argc > 4 ? atoi(argv[4]) : 1;
    long max_frames = argc > 5 ? atol(argv[5]) : 0;
    av_register_all();
    av_log_set_level(AV_LOG_ERROR);

    AVFormatContext *fmt = NULL;
    AVInputFormat *force = argc > 6 ? av_find_input_format(argv[6]) : NULL;   /* e.g. raw "h264" */
    if (avformat_open_input(&fmt, path, force, NULL) < 0 || avformat_find_stream_info(fmt, NULL) < 0) {
        printf("error=open\n"); return 3;
    }
    printf("container=%s duration_s=%.1f\n", fmt->iformat->name, fmt->duration > 0 ? fmt->duration / 1e6 : -1.0);
    int vi = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
    int ai = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, vi, NULL, 0);
    if (vi < 0) { printf("error=no-video\n"); return 4; }
    AVCodecParameters *vp = fmt->streams[vi]->codecpar;
    AVCodec *vc = avcodec_find_decoder(vp->codec_id);
    if (!vc) { printf("error=no-decoder codec_id=%d\n", vp->codec_id); return 4; }
    AVCodecContext *vctx = avcodec_alloc_context3(vc);
    avcodec_parameters_to_context(vctx, vp);
    vctx->thread_count = threads;
    vctx->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
    if (avcodec_open2(vctx, vc, NULL) < 0) { printf("error=decoder-open\n"); return 4; }
    AVRational fr = fmt->streams[vi]->avg_frame_rate;
    printf("video=%s %dx%d fps_nominal=%.3f threads=%d\n", vc->name, vp->width, vp->height,
           fr.den ? av_q2d(fr) : 0.0, threads);

    AVCodecContext *actx = NULL;
    if (ai >= 0) {
        AVCodecParameters *ap = fmt->streams[ai]->codecpar;
        AVCodec *ac = avcodec_find_decoder(ap->codec_id);
        if (ac) {
            actx = avcodec_alloc_context3(ac);
            avcodec_parameters_to_context(actx, ap);
            if (avcodec_open2(actx, ac, NULL) < 0) { avcodec_free_context(&actx); }
            else printf("audio=%s rate=%d channels=%d\n", ac->name, ap->sample_rate, ap->channels);
        } else printf("audio=unsupported codec_id=%d\n", ap->codec_id);
    }

    AVPacket pkt; av_init_packet(&pkt);
    AVFrame *frame = av_frame_alloc(), *aframe = av_frame_alloc();
    struct SwsContext *sws = NULL;
    uint8_t *dst = convert ? malloc(1920 * 1080 * 4) : NULL;
    double t0 = now_s(), dec_t = 0, cvt_t = 0, aud_t = 0, first_pts = -1, last_pts = -1;
    long frames = 0, aframes = 0, errors = 0;
    AVRational tb = fmt->streams[vi]->time_base;
    int eof = 0;
    while (now_s() - t0 < limit && (!max_frames || frames < max_frames)) {
        if (!eof) {
            int r = av_read_frame(fmt, &pkt);
            if (r < 0) { eof = 1; avcodec_send_packet(vctx, NULL); }
            else if (pkt.stream_index == vi) {
                double a = now_s();
                if (avcodec_send_packet(vctx, &pkt) < 0) errors++;
                dec_t += now_s() - a;
                av_packet_unref(&pkt);
            } else if (actx && pkt.stream_index == ai) {
                double a = now_s();
                if (avcodec_send_packet(actx, &pkt) >= 0)
                    while (avcodec_receive_frame(actx, aframe) >= 0) aframes++;
                aud_t += now_s() - a;
                av_packet_unref(&pkt);
                continue;
            } else { av_packet_unref(&pkt); continue; }
        }
        for (;;) {
            double a = now_s();
            int r = avcodec_receive_frame(vctx, frame);
            dec_t += now_s() - a;
            if (r < 0) { if (eof && r == AVERROR_EOF) goto done; break; }
            frames++;
            int64_t pts = frame->pts != AV_NOPTS_VALUE ? frame->pts : frame->pkt_dts;
            if (pts != AV_NOPTS_VALUE) { double s = pts * av_q2d(tb); if (first_pts < 0) first_pts = s; last_pts = s; }
            if (convert) {
                a = now_s();
                sws = sws_getCachedContext(sws, frame->width, frame->height, frame->format,
                                           1920, 1080, AV_PIX_FMT_BGRA, SWS_FAST_BILINEAR, NULL, NULL, NULL);
                uint8_t *d[4] = {dst}; int ls[4] = {1920 * 4};
                if (sws) sws_scale(sws, (const uint8_t * const *)frame->data, frame->linesize, 0, frame->height, d, ls);
                cvt_t += now_s() - a;
            }
            if (frames == 1) printf("pix_fmt=%s\n", av_get_pix_fmt_name(frame->format));
        }
    }
done:;
    double wall = now_s() - t0;
    struct rusage ru; getrusage(RUSAGE_SELF, &ru);
    double content = last_pts > first_pts ? last_pts - first_pts : 0;
    printf("frames=%ld audio_frames=%ld decode_errors=%ld\n", frames, aframes, errors);
    printf("wall_s=%.2f decode_s=%.2f convert_s=%.2f audio_s=%.2f content_s=%.2f\n", wall, dec_t, cvt_t, aud_t, content);
    printf("cpu_user_s=%.2f cpu_sys_s=%.2f peak_rss_kb=%ld\n", ru.ru_utime.tv_sec + ru.ru_utime.tv_usec / 1e6,
           ru.ru_stime.tv_sec + ru.ru_stime.tv_usec / 1e6, ru.ru_maxrss);
    printf("AVBENCH_RESULT codec=%s size=%dx%d decode_fps=%.1f pipeline_fps=%.1f realtime_x=%.2f\n",
           vc->name, vp->width, vp->height, dec_t > 0 ? frames / dec_t : 0, wall > 0 ? frames / wall : 0,
           wall > 0 && content > 0 ? content / wall : 0);
    sws_freeContext(sws); free(dst);
    av_frame_free(&frame); av_frame_free(&aframe);
    avcodec_free_context(&vctx); avcodec_free_context(&actx);
    avformat_close_input(&fmt);
    return 0;
}
