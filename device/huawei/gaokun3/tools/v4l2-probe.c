/*
 * v4l2-probe：探测/dev/videoN输入与输出方向支持的像素格式及分辨率上限。
 *
 * Venus固件在HFI sys_init阶段上报的编解码能力未导出至sysfs，本工具用于实测驱动能力，
 * 以准确配置ro.vendor.v4l2_codec2.*.supported.*与media_codecs_c2.xml。
 * 交叉编译：aarch64-linux-gnu-gcc -static -O2 -o v4l2-probe v4l2-probe.c
 */
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <linux/videodev2.h>

static void try_sizes(int fd, unsigned type, unsigned pixfmt);

static void dump(int fd, unsigned type, const char *label)
{
    struct v4l2_fmtdesc f;
    unsigned i;

    printf("  %s:", label);
    puts("");
    for (i = 0; ; i++) {
        memset(&f, 0, sizeof(f));
        f.index = i;
        f.type = type;
        if (ioctl(fd, VIDIOC_ENUM_FMT, &f) != 0)
            break;
        printf("    %c%c%c%c  %s",
               (char)(f.pixelformat & 0xff),
               (char)((f.pixelformat >> 8) & 0xff),
               (char)((f.pixelformat >> 16) & 0xff),
               (char)((f.pixelformat >> 24) & 0xff),
               f.description);
        if (f.flags & V4L2_FMT_FLAG_COMPRESSED)
            printf("   [compressed]");
        /* 同步探测分辨率范围，避免media_codecs配置超出硬件实际能力。 */
        {
            struct v4l2_frmsizeenum fs;
            memset(&fs, 0, sizeof(fs));
            fs.index = 0;
            fs.pixel_format = f.pixelformat;
            if (ioctl(fd, VIDIOC_ENUM_FRAMESIZES, &fs) == 0) {
                if (fs.type == V4L2_FRMSIZE_TYPE_STEPWISE ||
                    fs.type == V4L2_FRMSIZE_TYPE_CONTINUOUS)
                    printf("   %ux%u..%ux%u step %ux%u",
                           fs.stepwise.min_width, fs.stepwise.min_height,
                           fs.stepwise.max_width, fs.stepwise.max_height,
                           fs.stepwise.step_width, fs.stepwise.step_height);
                else
                    printf("   %ux%u", fs.discrete.width, fs.discrete.height);
            }
        }
        puts("");
        if (f.flags & V4L2_FMT_FLAG_COMPRESSED)
            try_sizes(fd, type, f.pixelformat);
    }
    if (i == 0)
        puts("    (无)");
}

/*
 * ENUM_FRAMESIZES仅返回驱动总包络（本机为128x128..8192x8192），
 * 通过VIDIOC_TRY_FMT传入大分辨率并观察驱动钳位结果以确认各格式真实上限。
 */
static void try_sizes(int fd, unsigned type, unsigned pixfmt)
{
    static const unsigned probes[][2] = {
        {1920, 1080}, {3840, 2160}, {4096, 2160}, {7680, 4320}, {8192, 8192}
    };
    unsigned i;

    for (i = 0; i < sizeof(probes) / sizeof(probes[0]); i++) {
        struct v4l2_format fmt;
        memset(&fmt, 0, sizeof(fmt));
        fmt.type = type;
        fmt.fmt.pix_mp.pixelformat = pixfmt;
        fmt.fmt.pix_mp.width = probes[i][0];
        fmt.fmt.pix_mp.height = probes[i][1];
        fmt.fmt.pix_mp.num_planes = 1;
        if (ioctl(fd, VIDIOC_TRY_FMT, &fmt) != 0)
            printf("      %ux%u -> 失败", probes[i][0], probes[i][1]);
        else
            printf("      %ux%u -> %ux%u", probes[i][0], probes[i][1],
                   fmt.fmt.pix_mp.width, fmt.fmt.pix_mp.height);
        puts("");
    }
}

int main(int argc, char **argv)
{
    int i;

    for (i = 1; i < argc; i++) {
        struct v4l2_capability cap;
        int fd = open(argv[i], O_RDWR);

        printf("== %s ==", argv[i]);
        puts("");
        if (fd < 0) {
            perror("    open");
            continue;
        }
        memset(&cap, 0, sizeof(cap));
        if (ioctl(fd, VIDIOC_QUERYCAP, &cap) == 0) {
            printf("  driver=%s card=%s bus=%s", cap.driver, cap.card, cap.bus_info);
            puts("");
        }
        /* 解码器：OUTPUT为压缩流输入、CAPTURE为原始帧输出；编码器相反。 */
        dump(fd, V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE, "OUTPUT (送进去的格式)");
        dump(fd, V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, "CAPTURE (取出来的格式)");
        close(fd);
    }
    return 0;
}
