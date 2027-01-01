/* LD_PRELOAD shim: a fake 8bpp Kindle Oasis framebuffer for host testing.
 * Intercepts open("/dev/fb0") -> memfd, answers fb ioctls, swallows eink refreshes.
 * fakefb_dump(path) writes the current screen as a PGM. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#define W 1264
#define H 1680
static int fbfd_fake = -1;
static int rot = 3; /* Kindle's native portrait reports rotate=3 */
#define ODD (((rot ^ 3) & 1) != 0) /* landscape when parity differs from the native 3 */

static int make_fb(void)
{
	if (fbfd_fake >= 0) return dup(fbfd_fake);
	fbfd_fake = memfd_create("fakefb", 0);
	if (ftruncate(fbfd_fake, (off_t) W * H) != 0) return -1;
	void* p = mmap(NULL, (size_t) W * H, PROT_READ | PROT_WRITE, MAP_SHARED, fbfd_fake, 0);
	memset(p, 0xFF, (size_t) W * H);
	munmap(p, (size_t) W * H);
	return dup(fbfd_fake);
}

static int is_fb(const char* p) { return p && (!strcmp(p, "/dev/fb0") || !strcmp(p, "/dev/graphics/fb0")); }

int open(const char* path, int flags, ...)
{
	static int (*real)(const char*, int, ...) = NULL;
	if (!real) real = dlsym(RTLD_NEXT, "open");
	if (is_fb(path)) return make_fb();
	va_list ap; va_start(ap, flags); int mode = va_arg(ap, int); va_end(ap);
	return real(path, flags, mode);
}
int open64(const char* path, int flags, ...)
{
	static int (*real)(const char*, int, ...) = NULL;
	if (!real) real = dlsym(RTLD_NEXT, "open64");
	if (is_fb(path)) return make_fb();
	va_list ap; va_start(ap, flags); int mode = va_arg(ap, int); va_end(ap);
	return real(path, flags, mode);
}

static int fd_is_fake(int fd)
{
	if (fbfd_fake < 0) return 0;
	char a[64], b[64], la[256], lb[256];
	snprintf(a, sizeof a, "/proc/self/fd/%d", fd);
	snprintf(b, sizeof b, "/proc/self/fd/%d", fbfd_fake);
	ssize_t n1 = readlink(a, la, sizeof la - 1), n2 = readlink(b, lb, sizeof lb - 1);
	if (n1 < 0 || n2 < 0) return 0;
	la[n1] = lb[n2] = 0;
	return !strcmp(la, lb);
}

int ioctl(int fd, unsigned long req, ...)
{
	static int (*real)(int, unsigned long, ...) = NULL;
	if (!real) real = dlsym(RTLD_NEXT, "ioctl");
	va_list ap; va_start(ap, req); void* arg = va_arg(ap, void*); va_end(ap);
	if (!fd_is_fake(fd)) return real(fd, req, arg);
	if (req == FBIOGET_VSCREENINFO) {
		struct fb_var_screeninfo* v = arg;
		memset(v, 0, sizeof *v);
		int lw = ODD ? H : W, lh = ODD ? W : H;
		v->xres = v->xres_virtual = (unsigned) lw;
		v->yres = v->yres_virtual = (unsigned) lh;
		v->bits_per_pixel = 8; v->grayscale = 1;
		v->width = 107; v->height = 142; /* mm-ish -> ~300 dpi */
		v->rotate = (unsigned) rot;
		return 0;
	}
	if (req == FBIOPUT_VSCREENINFO) {
		struct fb_var_screeninfo* v = arg;
		rot = (int) v->rotate;
		return 0;
	}
	if (req == FBIOGET_FSCREENINFO) {
		struct fb_fix_screeninfo* f = arg;
		memset(f, 0, sizeof *f);
		strcpy(f->id, "mxc_epdc_fb");
		f->smem_len = W * H; f->line_length = ODD ? H : W;
		f->type = FB_TYPE_PACKED_PIXELS; f->visual = FB_VISUAL_STATIC_PSEUDOCOLOR;
		return 0;
	}
	/* RK_FB_LOG: a line for each refresh. Every kernel's request starts with the area: top, left, width, height */
	if (((req >> 8) & 0xFF) == 'F' && (req & 0xFF) == 0x2E && getenv("RK_FB_LOG")) {
		const unsigned* r = arg;
		FILE* f = fopen(getenv("RK_FB_LOG"), "a");
		if (f) { fprintf(f, "%u %u %u %u wfm=%u mode=%u\n", r[1], r[0], r[2], r[3], r[4], r[5]); fclose(f); }
	}
	return 0; /* refreshes, waits, rotation puts: pretend success */
}

int fakefb_dump(const char* path)
{
	if (fbfd_fake < 0) return -1;
	unsigned char* p = mmap(NULL, (size_t) W * H, PROT_READ, MAP_SHARED, fbfd_fake, 0);
	FILE* f = fopen(path, "wb");
	if (!f) return -1;
	fprintf(f, "P5\n%d %d\n255\n", ODD ? H : W, ODD ? W : H);
	fwrite(p, 1, (size_t) W * H, f);
	fclose(f);
	munmap(p, (size_t) W * H);
	return 0;
}
