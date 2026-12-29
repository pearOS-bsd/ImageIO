/* macOS: classify the exports of Apple's ImageIO and print the value of its CFString constants.  BSD-2-Clause.
 * usage: dumpsyms NAMES > symbols.tsv   (NAMES: one exported symbol per line, with the leading underscore)
 * columns: name, kind (func, str, data, objc, missing), value of a string constant */
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <mach-o/getsect.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    void *image = dlopen("/System/Library/Frameworks/ImageIO.framework/Versions/A/ImageIO", RTLD_NOW);
    if (!image) return 1;
    const struct mach_header_64 *mh = NULL;
    for (uint32_t i = 0; i < _dyld_image_count(); i++)
        if (strstr(_dyld_get_image_name(i), "/ImageIO.framework/Versions/A/ImageIO"))
            mh = (const struct mach_header_64 *)_dyld_get_image_header(i);
    if (!mh) return 1;
    unsigned long textsize = 0;
    const uint8_t *text = getsectiondata(mh, "__TEXT", "__text", &textsize);
    FILE *f = fopen(argv[1], "r");
    if (!f) return 1;
    char line[1024];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = 0;
        if (!line[0]) continue;
        const uint8_t *p = dlsym(image, line + 1);
        if (!p) { printf("%s\tmissing\t\n", line); continue; }
        if (strncmp(line, "_OBJC_", 6) == 0) { printf("%s\tobjc\t\n", line); continue; }
        if (p >= text && p < text + textsize) { printf("%s\tfunc\t\n", line); continue; }
        /* a constant of type CFStringRef: the variable points at a constant string object */
        const void *value = *(const void *const *)p;
        Dl_info info;
        if (value && ((uintptr_t)value & 7) == 0 && dladdr(value, &info) &&
            (strncmp(line, "_k", 2) == 0 || strncmp(line, "_IIO", 4) == 0) &&
            /* only an object of the constant string class: CFGetTypeID would crash on other pointers */
            (*(const uintptr_t *)value & 0x00007ffffffffff8ULL) ==
                (*(const uintptr_t *)(const void *)CFSTR("x") & 0x00007ffffffffff8ULL)) {
            char buf[1024];
            if (CFStringGetCString(value, buf, sizeof buf, kCFStringEncodingUTF8)) {
                printf("%s\tstr\t%s\n", line, buf);
                continue;
            }
        }
        unsigned long long raw = 0;
        memcpy(&raw, p, sizeof raw);
        printf("%s\tdata\t%llx\n", line, raw);
    }
    return 0;
}
