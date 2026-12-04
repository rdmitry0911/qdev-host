/*
 * gva_payload.c - write a multi-frame guest decode payload for the AppleGVA
 * E2E (plan U1/U3): a stream generated with libx264/libx265 (MP4 round trip ->
 * avcC/hvcC + length-prefixed samples, as VideoToolbox gets them from a movie)
 * and the software oracle's MD5 per decode index (packed cropped NV12).
 *
 *   gva-payload <dir> h264|hevc|hevc10 <w> <h> <n> [mincu16]
 *
 * mincu16 (HEVC): x265 min-cu-size=16, so a size that is not a multiple of 16 is
 * coded padded with a conformance window (1080 lines coded 1088, as Apple's
 * encoders and the reference's 1080 Main 10 stream have it; CT-P010-08).
 *
 * hevc10 = HEVC Main 10 (libx265 yuv420p10le): the oracle MD5s are of packed cropped
 * P010 ('x420': each 10-bit sample in the high bits of a little-endian 16-bit word)
 * and codec.txt gets a fifth field, the bit depth (10).
 *
 *   gva-payload <dir> annexb <file.h264>
 *
 * annexb: an existing H.264 Annex-B elementary stream (e.g. an x264 .h264 with B-frames, L22 B1b) instead of a
 * generated one: one sample per access unit (H.264 7.4.1.2.3: a new access unit starts at an SEI/SPS/PPS/AUD NAL or
 * at a VCL NAL with first_mb_in_slice == 0, after a VCL NAL of the current one), every NAL kept in its sample (the
 * stream's in-band parameter sets stay in-band); record.bin = an avcC of its first SPS and PPS (4-byte lengths, no
 * High-profile extension fields). The oracle is the same libavcodec decode per decode index.
 *
 * Files: codec.txt ("avc1|hvc1 W H N [10]"), record.bin (avcC/hvcC), samples.bin
 * (per sample: u32 big-endian length, bytes), md5.txt (one hex MD5 per decode
 * index). Test tooling only.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "test_lavc_util.h"

static int add_sample(stream *s, const uint8_t *b, size_t n)
{
    if (s->n >= MAXF || !(s->pkt[s->n] = malloc(n))) return -1;
    memcpy(s->pkt[s->n], b, n);
    s->pkt_len[s->n++] = n;
    return 0;
}

static int load_annexb(const char *path, stream *s)
{
    FILE *f = fopen(path, "rb");
    uint8_t *b = NULL, *au = NULL;
    const uint8_t *sps = NULL, *pps = NULL;
    size_t n = 0, sl = 0, pl = 0, al = 0, i = 0;
    long l;
    int seen_vcl = 0, rc = -1;

    memset(s, 0, sizeof *s);
    if (!f) return -1;
    fseek(f, 0, SEEK_END); l = ftell(f); fseek(f, 0, SEEK_SET);
    if (l > 0 && (b = malloc((size_t)l)) && fread(b, 1, (size_t)l, f) == (size_t)l) n = (size_t)l;
    fclose(f);
    s->pkt = calloc(MAXF, sizeof *s->pkt); s->pkt_len = calloc(MAXF, sizeof *s->pkt_len);
    if (!n || !(au = malloc(n + 4 * n / 3 + 16)) || !s->pkt || !s->pkt_len) goto out;
    while (i + 3 <= n && !(b[i] == 0 && b[i + 1] == 0 && b[i + 2] == 1)) i++;
    while (i + 3 <= n) {
        size_t st = i + 3, e = st;
        while (e + 3 <= n && !(b[e] == 0 && b[e + 1] == 0 && b[e + 2] == 1)) e++;
        if (e + 3 > n) e = n;
        i = e;
        while (e > st && b[e - 1] == 0) e--;               /* a 4-byte start code / trailing_zero_8bits */
        if (e <= st) continue;
        int t = b[st] & 0x1f, vcl = t == 1 || t == 5;
        if (seen_vcl && ((t >= 6 && t <= 9) || (t >= 14 && t <= 18) || (vcl && e - st > 1 && (b[st + 1] & 0x80)))) {
            if (add_sample(s, au, al)) goto out;           /* first_mb_in_slice == 0: ue(v) '1' */
            al = 0; seen_vcl = 0;
        }
        if (t == 7 && !sps) { sps = b + st; sl = e - st; }
        if (t == 8 && !pps) { pps = b + st; pl = e - st; }
        au[al] = (uint8_t)((e - st) >> 24); au[al + 1] = (uint8_t)((e - st) >> 16);
        au[al + 2] = (uint8_t)((e - st) >> 8); au[al + 3] = (uint8_t)(e - st);
        memcpy(au + al + 4, b + st, e - st);
        al += 4 + (e - st);
        seen_vcl |= vcl;
    }
    if (al && seen_vcl && add_sample(s, au, al)) goto out;
    if (!sps || !pps || sl < 4 || sl > 0xffff || pl > 0xffff) goto out;
    s->extradata_len = 6 + 2 + sl + 1 + 2 + pl;
    if (!(s->extradata = malloc(s->extradata_len))) goto out;
    uint8_t *x = s->extradata;
    x[0] = 1; x[1] = sps[1]; x[2] = sps[2]; x[3] = sps[3]; x[4] = 0xFF; x[5] = 0xE1;
    x[6] = (uint8_t)(sl >> 8); x[7] = (uint8_t)sl; memcpy(x + 8, sps, sl);
    x += 8 + sl;
    x[0] = 1; x[1] = (uint8_t)(pl >> 8); x[2] = (uint8_t)pl; memcpy(x + 3, pps, pl);
    s->id = AV_CODEC_ID_H264;
    rc = 0;
out:
    free(b); free(au);
    return rc;
}

int main(int argc, char **argv)
{
    stream s;
    static oracle o;
    char p[1024];
    FILE *f;
    int i, k, w, h, n, hevc, ten;
    if (argc == 4 && !strcmp(argv[2], "annexb")) {
        if (load_annexb(argv[3], &s) != 0) { fprintf(stderr, "%s: not a usable H.264 Annex-B stream (at most %d access units)\n", argv[3], MAXF); return 1; }
        if (run_oracle(&s, &o) != 0 || o.n_out != s.n || o.bits != 8) { fprintf(stderr, "oracle %d/%d\n", o.n_out, s.n); return 1; }
        s.w = o.w; s.h = o.h;
        ten = hevc = 0;
        goto write;
    }
    if (argc < 6) { fprintf(stderr, "usage: %s <dir> h264|h264nob|h264nobhigh|hevc|hevc10 <w> <h> <n> [mincu16]\n"
                                    "       %s <dir> annexb <file.h264>\n", argv[0], argv[0]); return 2; }
    /* h264nob: the same H.264 without B-frames (x264 then writes pic_order_cnt_type 2: backend=v4l2's admitted
     * streams, L22 B0/B1); h264nobhigh: that in High profile (CABAC, 8x8 transform) with the JVT scaling matrices
     * in the SPS (the High SPS prelude of V4L2-ADMIT-01) */
    const int nob = !strcmp(argv[2], "h264nob"), nobhigh = !strcmp(argv[2], "h264nobhigh");
    int mincu16 = argc > 6 && !strcmp(argv[6], "mincu16");
    ten = !strcmp(argv[2], "hevc10");
    hevc = ten || !strcmp(argv[2], "hevc");
    w = atoi(argv[3]); h = atoi(argv[4]); n = atoi(argv[5]);
    if (n > MAXF) n = MAXF;
    if (make_stream(hevc ? "libx265" : "libx264",
                    hevc ? (mincu16 ? "bframes=3:keyint=8:scenecut=0:min-cu-size=16:log-level=error"
                                    : "bframes=3:keyint=8:scenecut=0:log-level=error")
                         : nobhigh ? "bframes=0:ref=3:keyint=12:min-keyint=12:scenecut=0:cabac=1:8x8dct=1:cqm=jvt"
                         : nob ? "bframes=0:ref=3:keyint=12:min-keyint=12:scenecut=0"
                         : "bframes=2:ref=3:keyint=12:min-keyint=12:scenecut=0",
                    ten ? AV_PIX_FMT_YUV420P10LE : AV_PIX_FMT_YUV420P, w, h, n,
                    ten ? "pl265m10" : hevc ? "pl265" : "pl264", &s) != 0) return 1;
    if (run_oracle(&s, &o) != 0 || o.n_out != n) { fprintf(stderr, "oracle %d/%d\n", o.n_out, n); return 1; }
    if (o.bits != (ten ? 10 : 8)) { fprintf(stderr, "oracle bit depth %d\n", o.bits); return 1; }
write:
    snprintf(p, sizeof p, "%s/codec.txt", argv[1]);
    f = fopen(p, "w"); if (!f) return 1;
    if (ten) fprintf(f, "hvc1 %d %d %d 10\n", s.w, s.h, s.n);
    else fprintf(f, "%s %d %d %d\n", hevc ? "hvc1" : "avc1", s.w, s.h, s.n);
    fclose(f);
    snprintf(p, sizeof p, "%s/record.bin", argv[1]);
    f = fopen(p, "wb"); if (!f) return 1;
    fwrite(s.extradata, 1, s.extradata_len, f); fclose(f);
    snprintf(p, sizeof p, "%s/samples.bin", argv[1]);
    f = fopen(p, "wb"); if (!f) return 1;
    for (i = 0; i < s.n; i++) {
        uint8_t be[4] = { (uint8_t)(s.pkt_len[i] >> 24), (uint8_t)(s.pkt_len[i] >> 16),
                          (uint8_t)(s.pkt_len[i] >> 8), (uint8_t)s.pkt_len[i] };
        fwrite(be, 1, 4, f); fwrite(s.pkt[i], 1, s.pkt_len[i], f);
    }
    fclose(f);
    snprintf(p, sizeof p, "%s/md5.txt", argv[1]);
    f = fopen(p, "w"); if (!f) return 1;
    for (i = 0; i < s.n; i++) {
        for (k = 0; k < 16; k++) fprintf(f, "%02x", o.md5[i][k]);
        fprintf(f, "\n");
    }
    fclose(f);
    printf("payload %s: %s %dx%d %d samples, %d-bit\n", argv[1], hevc ? "hvc1" : "avc1", s.w, s.h, s.n, ten ? 10 : 8);
    stream_free(&s);
    return 0;
}
