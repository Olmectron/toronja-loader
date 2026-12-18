// FFmpeg's AAC decoder behind the firmware's pipe 3 (runtime/audio/dsp_core.cpp), linked only into the games with AAC music. tools/aac_build.sh builds
// the libraries. One ADTS frame in, 16 bit samples out per channel.
extern "C" {
#include <libavcodec/avcodec.h>
}
#include <cstdio>
#include <cstring>

#ifdef __WIIU__
// libavutil's file opening, which decoding never reaches, asks for this, and wut's brings in its socket library: network imports and a connection attempt at every start of the game
extern "C" int fcntl(int, int, ...) { return -1; }
#endif

#ifdef AAC_FF_DIRECT
// The Switch (tools/switch/build_switch.py, devkitPro's switch-ffmpeg): the AAC decoder itself, not avcodec_find_decoder, whose list of
// every codec would link all of them and the libraries they need. An FFCodec starts with its AVCodec.
extern "C" const AVCodec ff_aac_decoder;
// FFmpeg 7's avcodec_open2 asks avcodec_find_decoder for codecs a codec wraps, and that list (allcodecs.o) names every codec, and
// through them zlib, dav1d, libswresample: the link failed for want of them. The list's five functions here, knowing only AAC, keep
// allcodecs.o out of the link.
extern "C" {
const AVCodec *av_codec_iterate(void **opaque) {
    if (*opaque) return nullptr;
    *opaque = (void *)1;
    return &ff_aac_decoder;
}
const AVCodec *avcodec_find_decoder(enum AVCodecID id) { return id == AV_CODEC_ID_AAC ? &ff_aac_decoder : nullptr; }
const AVCodec *avcodec_find_decoder_by_name(const char *name) { return name && !strcmp(name, ff_aac_decoder.name) ? &ff_aac_decoder : nullptr; }
const AVCodec *avcodec_find_encoder(enum AVCodecID) { return nullptr; }
const AVCodec *avcodec_find_encoder_by_name(const char *) { return nullptr; }
}
#endif

// (FFmpeg 5.1 moved the channel count into ch_layout, and 7 took the old field away: devkitPro's switch-ffmpeg is 7)
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(59, 24, 100)
static int frame_channels(const AVFrame *f) { return f->ch_layout.nb_channels; }
#else
static int frame_channels(const AVFrame *f) { return f->channels; }
#endif

static AVCodecContext *ctx;
static AVPacket *pkt;
static AVFrame *frame;

static short to_s16(float x) {
    const int v = (int)(x * 32768.0f + (x >= 0 ? 0.5f : -0.5f));
    return v > 32767 ? 32767 : v < -32768 ? -32768 : (short)v;
}

extern "C" void aac_host_reset() {
    if (ctx) avcodec_flush_buffers(ctx);
}

// the samples per channel written, or 0 if the frame can't be decoded
extern "C" int aac_host_decode(const unsigned char *src, unsigned size, short *left, short *right, unsigned *rate, unsigned *channels) {
    static unsigned char in[8192 + AV_INPUT_BUFFER_PADDING_SIZE];  // the decoder reads a little past its input; an ADTS frame's length is 13 bits
    if (!ctx) {
        av_log_set_level(AV_LOG_QUIET);  // a bad frame gives silence, and the caller says so
#ifdef AAC_FF_DIRECT
        const AVCodec *c = &ff_aac_decoder;
#else
        const AVCodec *c = avcodec_find_decoder(AV_CODEC_ID_AAC);
#endif
        ctx = avcodec_alloc_context3(c);
        pkt = av_packet_alloc();
        frame = av_frame_alloc();
        if (!ctx || !pkt || !frame || avcodec_open2(ctx, c, nullptr) < 0) {
            fprintf(stderr, "aac: the decoder didn't start\n");
            avcodec_free_context(&ctx);
            return 0;
        }
    }
    if (size == 0 || size > 8192) return 0;
    memcpy(in, src, size);
    memset(in + size, 0, AV_INPUT_BUFFER_PADDING_SIZE);
    pkt->data = in;
    pkt->size = size;
    if (avcodec_send_packet(ctx, pkt) < 0 || avcodec_receive_frame(ctx, frame) < 0 || frame->format != AV_SAMPLE_FMT_FLTP || frame->nb_samples > 2048) return 0;
    const float *l = (const float *)frame->extended_data[0], *r = frame_channels(frame) > 1 ? (const float *)frame->extended_data[1] : l;
    for (int i = 0; i < frame->nb_samples; i++) {
        left[i] = to_s16(l[i]);
        right[i] = to_s16(r[i]);
    }
    *rate = frame->sample_rate;
    *channels = (unsigned)frame_channels(frame);
    return frame->nb_samples;
}
