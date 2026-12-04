/*
 * test_v4l2_admit.c - V4L2-ADMIT-01 (vtpv_v4l2.h): the backend=v4l2 admission of an H.264 SPS, no device.
 *
 * Reference contract: ITU-T H.264 (08/2021) 7.3.2.1.1 seq_parameter_set_data() syntax, 7.3.2.1.1.1 scaling_list(),
 * 7.4.1 emulation prevention (0x000003), 8.2.1.3 (pic_order_cnt_type 2: output order = decoding order). Admit exactly:
 * pic_order_cnt_type 2, chroma_format_idc 1, bit depth 8/8, frame_mbs_only_flag 1; refuse any other well-formed SPS;
 * a truncated SPS or a non-SPS NAL is malformed (<0). Fixtures are written field by field from that syntax table
 * (the expected answer is the field value written, not the parser's output); emulation prevention is inserted as an
 * encoder must. Real encoder SPS (x264) are covered by test-v4l2-payload's records.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vtpv_v4l2.h"

static int failures, checks;
static void check(int ok, const char *what)
{
    printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
    checks++;
    failures += !ok;
}

typedef struct bw { uint8_t raw[256]; size_t bits; } bw;
static void put(bw *w, uint32_t v, int n)
{
    while (n-- > 0) {
        if ((v >> n) & 1u) w->raw[w->bits >> 3] |= (uint8_t)(0x80u >> (w->bits & 7));
        w->bits++;
    }
}
static void ue(bw *w, uint32_t v)
{
    uint32_t x = v + 1;
    int len = 0;
    while ((x >> len) > 1) len++;
    put(w, 0, len);
    put(w, x, len + 1);
}
static void se(bw *w, int32_t v) { ue(w, v > 0 ? (uint32_t)(2 * v - 1) : (uint32_t)(-2 * v)); }

/* NAL: header 0x67 then the RBSP with trailing bits, emulation prevention inserted */
static size_t finish(bw *w, uint8_t *nal)
{
    size_t n = 0, i, rl;
    int z = 0;
    put(w, 1, 1);
    while (w->bits & 7) put(w, 0, 1);
    rl = w->bits >> 3;
    nal[n++] = 0x67;
    for (i = 0; i < rl; i++) {
        if (z >= 2 && w->raw[i] <= 3) { nal[n++] = 3; z = 0; }
        nal[n++] = w->raw[i];
        z = w->raw[i] ? 0 : z + 1;
    }
    return n;
}

typedef struct sps_f {
    uint32_t profile, level, sps_id;
    uint32_t chroma, sep_plane, bd_l, bd_c;
    int scaling;            /* write seq_scaling_matrix_present_flag 1 with explicit lists */
    uint32_t poc;
    int poc1_cycle;         /* number of offsets in the POC type 1 cycle */
    uint32_t frame_mbs_only;
} sps_f;

static int high(uint32_t p)
{
    return p == 100 || p == 110 || p == 122 || p == 244 || p == 44 || p == 83 || p == 86 || p == 118 || p == 128 ||
           p == 138 || p == 139 || p == 134 || p == 135;
}

static size_t make_sps(const sps_f *f, uint8_t *nal)
{
    bw w;
    memset(&w, 0, sizeof w);
    put(&w, f->profile, 8);
    put(&w, 0, 8);                  /* constraint_set flags + reserved */
    put(&w, f->level, 8);
    ue(&w, f->sps_id);
    if (high(f->profile)) {
        ue(&w, f->chroma);
        if (f->chroma == 3) put(&w, f->sep_plane, 1);
        ue(&w, f->bd_l); ue(&w, f->bd_c);
        put(&w, 0, 1);              /* qpprime_y_zero_transform_bypass_flag */
        put(&w, f->scaling ? 1 : 0, 1);
        if (f->scaling) {
            int nl = f->chroma != 3 ? 8 : 12;
            for (int i = 0; i < nl; i++) {
                int size = i < 6 ? 16 : 64;
                put(&w, 1, 1);      /* seq_scaling_list_present_flag[i] */
                if (i == 1) { se(&w, -8); continue; }   /* nextScale 0 at j 0: useDefaultScalingMatrixFlag */
                /* a non-flat list: deltas walk 8 -> 20 -> ... then hold (delta 0); every delta_scale coded */
                for (int j = 0; j < size; j++) se(&w, j < 6 ? 2 + (i & 1) : (j == size - 1 ? -1 : 0));
            }
        }
    }
    ue(&w, 0);                      /* log2_max_frame_num_minus4 */
    ue(&w, f->poc);
    if (f->poc == 0) ue(&w, 2);     /* log2_max_pic_order_cnt_lsb_minus4 */
    else if (f->poc == 1) {
        put(&w, 0, 1); se(&w, -3); se(&w, 5);
        ue(&w, (uint32_t)f->poc1_cycle);
        for (int k = 0; k < f->poc1_cycle; k++) se(&w, k * 2 - 1);
    }
    ue(&w, 3); put(&w, 0, 1);       /* max_num_ref_frames, gaps_in_frame_num_value_allowed_flag */
    ue(&w, 39); ue(&w, 22);         /* 640x368 in macroblocks */
    put(&w, f->frame_mbs_only, 1);
    if (!f->frame_mbs_only) put(&w, 0, 1);
    put(&w, 1, 1);                  /* direct_8x8_inference_flag */
    put(&w, 0, 1); put(&w, 0, 1);   /* frame_cropping_flag, vui_parameters_present_flag */
    return finish(&w, nal);
}

static void expect(const char *what, const sps_f *f, int want, const char *why_has)
{
    uint8_t nal[300];
    size_t n = make_sps(f, nal);
    const char *why = NULL;
    int r = vtpv_v4l2_h264_admit(nal, n, &why);
    char line[256];
    int ok = r == want && (want != 0 || (why && why_has && strstr(why, why_has)));
    snprintf(line, sizeof line, "%s: admit %d (want %d)%s%s", what, r, want, why ? ", " : "", why ? why : "");
    check(ok, line);
}

int main(void)
{
    const sps_f base = { 66, 30, 0, 1, 0, 0, 0, 0, 2, 0, 1 };
    sps_f f;

    printf("== V4L2-ADMIT-01: H.264 SPS admission (ITU-T H.264 7.3.2.1.1, 8.2.1.3) ==\n");
    f = base; expect("Constrained Baseline, POC type 2", &f, 1, NULL);
    f = base; f.poc = 0; expect("Baseline, POC type 0", &f, 0, "pic_order_cnt_type");
    f = base; f.poc = 1; f.poc1_cycle = 3; expect("Baseline, POC type 1 (3 cycle offsets)", &f, 0, "pic_order_cnt_type");
    {
        uint8_t nal[300];
        const char *why = NULL;
        size_t n = make_sps(&f, nal);
        int result = vtpv_v4l2_h264_admit_order(nal, n, 1, &why);
        check(result == 0 && why && strstr(why, "pic_order_cnt_type"),
              "well-formed POC type 1 remains held even when decode-order capability is reported");
    }
    f = base; f.profile = 77; f.poc = 0; expect("Main, POC type 0 (a B-frame stream's SPS)", &f, 0, "pic_order_cnt_type");
    f = base; f.profile = 77; expect("Main, POC type 2", &f, 1, NULL);
    /* the High prelude: a parser that skipped it (or the scaling lists) would read the POC type from the wrong bits;
     * the POC 2 / POC 0 pair differs only in that field */
    f = base; f.profile = 100; expect("High 4:2:0 8-bit, no scaling matrix, POC type 2", &f, 1, NULL);
    f = base; f.profile = 100; f.scaling = 1; expect("High, 8 explicit scaling lists (one default), POC type 2", &f, 1, NULL);
    f = base; f.profile = 100; f.scaling = 1; f.poc = 0; expect("High, 8 scaling lists, POC type 0", &f, 0, "pic_order_cnt_type");
    f = base; f.profile = 100; f.scaling = 1; f.poc = 1; f.poc1_cycle = 2;
    expect("High, 8 scaling lists, POC type 1", &f, 0, "pic_order_cnt_type");
    f = base; f.profile = 122; f.chroma = 2; expect("High 4:2:2, POC type 2", &f, 0, "4:2:0");
    f = base; f.profile = 110; f.bd_l = 2; f.bd_c = 2; expect("High 10, POC type 2", &f, 0, "8-bit");
    f = base; f.profile = 244; f.chroma = 3; f.sep_plane = 1; f.scaling = 1;
    expect("High 4:4:4, separate planes, 12 scaling lists, POC type 2", &f, 0, "4:2:0");
    f = base; f.profile = 244; f.chroma = 3; f.scaling = 1; f.poc = 1; f.poc1_cycle = 4;
    expect("High 4:4:4, 12 scaling lists, POC type 1 (parsed through, refused on chroma)", &f, 0, "4:2:0");
    f = base; f.frame_mbs_only = 0; expect("Baseline, POC type 2, frame_mbs_only_flag 0", &f, 0, "interlaced");
    {
        /* emulation prevention: profile 66, constraint 0, level 0, sps_id 63 = ue 0000001000000 -> bytes 42 00 00 02:
         * the encoder must write 42 00 00 03 02; a parser that kept the 0x03 reads sps_id and POC type wrongly */
        uint8_t nal[300];
        f = base; f.level = 0; f.sps_id = 63;
        size_t n = make_sps(&f, nal);
        check(n > 5 && nal[1] == 0x42 && nal[2] == 0 && nal[3] == 0 && nal[4] == 3, "fixture: emulation prevention byte present");
        expect("Baseline, level 0, sps_id 63 (emulation prevention in the SPS), POC type 2", &f, 1, NULL);
        f.poc = 0;
        expect("the same with POC type 0", &f, 0, "pic_order_cnt_type");
    }
    {
        uint8_t nal[300];
        const char *why = NULL;
        f = base; f.profile = 100; f.scaling = 1;
        size_t n = make_sps(&f, nal);
        check(vtpv_v4l2_h264_admit(nal, 12, &why) < 0, "High SPS truncated inside the scaling lists: malformed (<0)");
        check(vtpv_v4l2_h264_admit(nal, 3, &why) < 0, "3-byte SPS: malformed");
        nal[0] = 0x68;
        check(vtpv_v4l2_h264_admit(nal, n, &why) < 0, "a PPS NAL (type 8): not an SPS (<0)");
        check(vtpv_v4l2_h264_admit(NULL, 0, NULL) < 0, "NULL: malformed, no crash with why NULL");
    }
    printf("%s: %d/%d checks\n", failures ? "FAIL" : "PASS", checks - failures, checks);
    return failures ? 1 : 0;
}
