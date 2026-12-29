/* CGImageMetadata against Apple's: tags, paths, enumeration, XMP read back.  BSD-2-Clause. */
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#include <stdio.h>
#include <string.h>

static void say(const char *label, CFTypeRef v) {
    char s[512] = "(null)";
    if (v && CFGetTypeID(v) == CFStringGetTypeID()) CFStringGetCString(v, s, sizeof s, kCFStringEncodingUTF8);
    else if (v && CFGetTypeID(v) == CFArrayGetTypeID()) snprintf(s, sizeof s, "array %ld", (long)CFArrayGetCount(v));
    else if (v && CFGetTypeID(v) == CFDictionaryGetTypeID()) snprintf(s, sizeof s, "dict %ld", (long)CFDictionaryGetCount(v));
    else if (v && CFGetTypeID(v) == CFNumberGetTypeID()) { double d = 0; CFNumberGetValue(v, kCFNumberDoubleType, &d); snprintf(s, sizeof s, "number %g", d); }
    else if (v) snprintf(s, sizeof s, "type %ld", (long)CFGetTypeID(v));
    printf("%s %s\n", label, s);
}

static void tag(const char *label, CGImageMetadataTagRef t) {
    if (!t) { printf("%s NULL\n", label); return; }
    printf("%s type %d\n", label, (int)CGImageMetadataTagGetType(t));
    say("  namespace", CGImageMetadataTagCopyNamespace(t));
    say("  prefix", CGImageMetadataTagCopyPrefix(t));
    say("  name", CGImageMetadataTagCopyName(t));
    say("  value", CGImageMetadataTagCopyValue(t));
}

static void dump(const char *label, CGImageMetadataRef m) {
    printf("%s %s\n", label, m ? "" : "NULL");
    if (!m) return;
    CFMutableArrayRef lines = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    const void *k[] = { kCGImageMetadataEnumerateRecursively }, *v[] = { kCFBooleanTrue };
    CFDictionaryRef o = CFDictionaryCreate(NULL, k, v, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CGImageMetadataEnumerateTagsUsingBlock(m, NULL, o, ^bool(CFStringRef path, CGImageMetadataTagRef t) {
        CFTypeRef value = CGImageMetadataTagCopyValue(t);
        CFStringRef line = CFStringCreateWithFormat(NULL, NULL, CFSTR("%@ type %d = %@"), path, (int)CGImageMetadataTagGetType(t),
            value && CFGetTypeID(value) == CFStringGetTypeID() ? value : CFSTR("-"));
        CFArrayAppendValue(lines, line);
        return true;
    });
    CFArraySortValues(lines, CFRangeMake(0, CFArrayGetCount(lines)), (CFComparatorFunction)CFStringCompare, NULL);
    for (CFIndex i = 0; i < CFArrayGetCount(lines); i++) say(" ", CFArrayGetValueAtIndex(lines, i));
}

int main(void) {
    CGMutableImageMetadataRef m = CGImageMetadataCreateMutable();
    printf("empty-tags %d\n", CGImageMetadataCopyTags(m) != NULL);
    printf("set-make %d\n", CGImageMetadataSetValueWithPath(m, NULL, CFSTR("tiff:Make"), CFSTR("pearOS & <co>")));
    printf("set-unknown %d\n", CGImageMetadataSetValueWithPath(m, NULL, CFSTR("nope:x"), CFSTR("y")));
    CFErrorRef err = NULL;
    printf("register %d\n", CGImageMetadataRegisterNamespaceForPrefix(m, CFSTR("http://example.org/ns/"), CFSTR("nope"), &err));
    printf("register-conflict %d", CGImageMetadataRegisterNamespaceForPrefix(m, CFSTR("http://example.org/other/"), CFSTR("tiff"), &err));
    printf(" code %ld\n", err ? (long)CFErrorGetCode(err) : 0L);
    printf("set-custom %d\n", CGImageMetadataSetValueWithPath(m, NULL, CFSTR("nope:x"), CFSTR("y")));
    const void *subjects[] = { CFSTR("one"), CFSTR("two") };
    CFArrayRef list = CFArrayCreate(NULL, subjects, 2, &kCFTypeArrayCallBacks);
    CGImageMetadataTagRef t = CGImageMetadataTagCreate(kCGImageMetadataNamespaceDublinCore, kCGImageMetadataPrefixDublinCore,
                                                       CFSTR("subject"), kCGImageMetadataTypeArrayUnordered, list);
    printf("set-tag %d\n", CGImageMetadataSetTagWithPath(m, NULL, CFSTR("dc:subject"), t));
    printf("matching %d\n", CGImageMetadataSetValueMatchingImageProperty(m, kCGImagePropertyExifDictionary,
                                                                          kCGImagePropertyExifUserComment, CFSTR("hello")));
    tag("make", CGImageMetadataCopyTagWithPath(m, NULL, CFSTR("tiff:Make")));
    tag("subject", CGImageMetadataCopyTagWithPath(m, NULL, CFSTR("dc:subject")));
    tag("item", CGImageMetadataCopyTagWithPath(m, NULL, CFSTR("dc:subject[1]")));
    tag("missing", CGImageMetadataCopyTagWithPath(m, NULL, CFSTR("dc:title")));
    say("string", CGImageMetadataCopyStringValueWithPath(m, NULL, CFSTR("dc:subject[0]")));
    dump("tags", m);
    CFDataRef xmp = CGImageMetadataCreateXMPData(m, NULL);
    printf("xmp %d\n", xmp != NULL);
    dump("read-back", CGImageMetadataCreateFromXMPData(xmp));
    dump("bad-xmp", CGImageMetadataCreateFromXMPData(CFDataCreate(NULL, (const UInt8 *)"<a>", 3)));
    CGColorSpaceRef rgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef c = CGBitmapContextCreate(NULL, 4, 3, 8, 16, rgb, (uint32_t)kCGImageAlphaNoneSkipLast);
    CGImageRef img = CGBitmapContextCreateImage(c);
    const char *const types[] = { "public.jpeg", "public.png", "public.tiff" };
    for (int i = 0; i < 3; i++) {
        CFStringRef type = CFStringCreateWithCString(NULL, types[i], kCFStringEncodingUTF8);
        CFMutableDataRef file = CFDataCreateMutable(NULL, 0);
        CGImageDestinationRef d = CGImageDestinationCreateWithData(file, type, 1, NULL);
        CGImageDestinationAddImageAndMetadata(d, img, m, NULL);
        printf("== %s finalize %d\n", types[i], CGImageDestinationFinalize(d));
        CGImageSourceRef s = CGImageSourceCreateWithData(file, NULL);
        CGImageMetadataRef back = CGImageSourceCopyMetadataAtIndex(s, 0, NULL);
        dump("file", back);
        if (back) tag("mark", CGImageMetadataCopyTagWithPath(back, NULL, CFSTR("iio:hasXMP")));
    }
    printf("remove %d\n", CGImageMetadataRemoveTagWithPath(m, NULL, CFSTR("tiff:Make")));
    printf("remove-again %d\n", CGImageMetadataRemoveTagWithPath(m, NULL, CFSTR("tiff:Make")));
    return 0;
}
