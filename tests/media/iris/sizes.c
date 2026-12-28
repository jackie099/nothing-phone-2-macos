/* Buffer sizes and counts for many streams: built once against upstream's calculator (-DUPSTREAM) and once against ours; the
 * two outputs must be the same: sizes.sha256 is the first one. */
#include <stdio.h>
#include "QcomIrisBuffers.h"
int main(void)
{
    static const unsigned size[][2] = {{128, 128}, {176, 144}, {320, 240}, {640, 368}, {640, 480}, {854, 480}, {1280, 720}, {1920, 1080}, {1080, 1920},
        {2560, 1440}, {2412, 1080}, {3840, 2160}, {4096, 2304}, {2160, 3840}, {7680, 4320}, {8192, 4320}};
    for (int codec = 0; codec < 3; ++codec) for (unsigned k = 0; k < sizeof size / sizeof *size; ++k) for (int ten = 0; ten < 2; ++ten)
    for (unsigned fw = 0; fw < 18; fw += fw ? 4 : 1) {
        const unsigned a = codec ? 32 : 16;
        struct qcom_iris_buffer_query q = {.codec = (enum qcom_iris_codec)codec, .crop_width = size[k][0], .crop_height = size[k][1], .fw_min_count = fw,
            .output_min_count = fw ? fw : codec == 2 ? 9 : 4, .num_vpp_pipe = 4, .ten_bit = ten, .max_mbpf = 138240, .stage = 2};
        q.src_width = (size[k][0] + a - 1) / a * a; q.src_height = (size[k][1] + a - 1) / a * a;
        q.dst_width = (size[k][0] + 127) / 128 * 128; q.dst_height = (size[k][1] + 31) / 32 * 32;
        for (int b = 1; b < QcomIrisBufTypeMax; ++b) printf("%d %ux%u %d %u: %d %u x%u\n", codec, size[k][0], size[k][1], ten, fw, b,
            qcom_iris_buffer_size(&q, (enum qcom_iris_buffer)b), qcom_iris_buffer_count(&q, (enum qcom_iris_buffer)b));
    }
}
