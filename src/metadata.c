/* CGImageMetadata: a tree of XMP tags, its paths, and the XMP packet read (expat) and written.  BSD-2-Clause. */
#include "internal.h"
#include <dispatch/dispatch.h>
#include <expat.h>

struct CGImageMetadataTag {
    uint8_t base[IIO_BASE_SIZE];
    CFStringRef ns, prefix, name;
    CGImageMetadataType type;
    CFTypeRef value;          /* a leaf; NULL when the tag has children */
    CFMutableArrayRef kids;   /* array items or structure fields */
};
typedef struct CGImageMetadataTag Tag;

struct CGImageMetadata {
    uint8_t base[IIO_BASE_SIZE];
    CFMutableArrayRef tags;
    CFMutableDictionaryRef spaces;   /* prefix -> namespace */
};
typedef struct CGImageMetadata Meta;

static const struct { const char *prefix, *ns; } standard[] = {
    { "exif", "http://ns.adobe.com/exif/1.0/" },
    { "exifEX", "http://cipa.jp/exif/1.0/" },
    { "exifAux", "http://ns.adobe.com/exif/1.0/aux/" },
    { "tiff", "http://ns.adobe.com/tiff/1.0/" },
    { "xmp", "http://ns.adobe.com/xap/1.0/" },
    { "xmpRights", "http://ns.adobe.com/xap/1.0/rights/" },
    { "dc", "http://purl.org/dc/elements/1.1/" },
    { "photoshop", "http://ns.adobe.com/photoshop/1.0/" },
    { "iptcCore", "http://iptc.org/std/Iptc4xmpCore/1.0/xmlns/" },
    { "iptcExt", "http://iptc.org/std/Iptc4xmpExt/2008-02-29/" },
};
#define NSTANDARD (sizeof standard / sizeof *standard)
#define RDF "http://www.w3.org/1999/02/22-rdf-syntax-ns#"

static CFStringRef str(const char *s) { return CFStringCreateWithCString(NULL, s, kCFStringEncodingUTF8); }

static void tag_finalize(CFTypeRef cf) {
    Tag *t = (Tag *)cf;
    if (t->ns) CFRelease(t->ns);
    if (t->prefix) CFRelease(t->prefix);
    if (t->name) CFRelease(t->name);
    if (t->value) CFRelease(t->value);
    if (t->kids) CFRelease(t->kids);
}

static void meta_finalize(CFTypeRef cf) {
    Meta *m = (Meta *)cf;
    if (m->tags) CFRelease(m->tags);
    if (m->spaces) CFRelease(m->spaces);
}

CFTypeID CGImageMetadataGetTypeID(void) {
    static CFTypeID type;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ type = iio_class("CGImageMetadata", meta_finalize); });
    return type;
}

CFTypeID CGImageMetadataTagGetTypeID(void) {
    static CFTypeID type;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ type = iio_class("CGImageMetadataTag", tag_finalize); });
    return type;
}

static Meta *meta_new(void) {
    Meta *m = iio_instance(CGImageMetadataGetTypeID(), sizeof *m - IIO_BASE_SIZE);
    m->tags = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    m->spaces = dict_new();
    for (size_t i = 0; i < NSTANDARD; i++) {
        CFStringRef p = str(standard[i].prefix), n = str(standard[i].ns);
        CFDictionarySetValue(m->spaces, p, n);
        CFRelease(p);
        CFRelease(n);
    }
    return m;
}

static Tag *tag_new(CFStringRef ns, CFStringRef prefix, CFStringRef name, CGImageMetadataType type) {
    Tag *t = iio_instance(CGImageMetadataTagGetTypeID(), sizeof *t - IIO_BASE_SIZE);
    t->ns = ns ? CFRetain(ns) : NULL;
    t->prefix = prefix ? CFRetain(prefix) : NULL;
    t->name = name ? CFRetain(name) : NULL;
    t->type = type;
    return t;
}

static bool container_type(CGImageMetadataType t) {
    return t == kCGImageMetadataTypeArrayOrdered || t == kCGImageMetadataTypeArrayUnordered ||
           t == kCGImageMetadataTypeAlternateArray || t == kCGImageMetadataTypeAlternateText ||
           t == kCGImageMetadataTypeStructure;
}

static void kid(Tag *t, Tag *k) {
    if (!t->kids) t->kids = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    CFArrayAppendValue(t->kids, k);
}

/* puts a value into a tag: arrays and dictionaries become children */
static bool set_value(Tag *t, CFTypeRef v) {
    if (t->value) CFRelease(t->value);
    if (t->kids) CFRelease(t->kids);
    t->value = NULL;
    t->kids = NULL;
    if (!v) return false;
    CFTypeID id = CFGetTypeID(v);
    if (id == CFArrayGetTypeID()) {
        if (!container_type(t->type) || t->type == kCGImageMetadataTypeStructure) t->type = kCGImageMetadataTypeArrayOrdered;
        t->kids = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
        for (CFIndex i = 0; i < CFArrayGetCount(v); i++) {
            CFTypeRef e = CFArrayGetValueAtIndex(v, i);
            if (CFGetTypeID(e) == CGImageMetadataTagGetTypeID()) {
                CFArrayAppendValue(t->kids, e);
            } else {
                CFStringRef n = CFStringCreateWithFormat(NULL, NULL, CFSTR("[%ld]"), (long)i);
                Tag *k = tag_new(t->ns, t->prefix, n, kCGImageMetadataTypeString);
                set_value(k, e);
                kid(t, k);
                CFRelease(k);
                CFRelease(n);
            }
        }
    } else if (id == CFDictionaryGetTypeID()) {
        t->type = kCGImageMetadataTypeStructure;
        t->kids = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
        CFIndex n = CFDictionaryGetCount(v);
        const void **keys = malloc(sizeof *keys * (size_t)(2 * n + 1)), **vals = keys + n;
        CFDictionaryGetKeysAndValues(v, keys, vals);
        for (CFIndex i = 0; i < n; i++) {
            if (CFGetTypeID(vals[i]) == CGImageMetadataTagGetTypeID()) {
                CFArrayAppendValue(t->kids, vals[i]);
            } else {
                Tag *k = tag_new(t->ns, t->prefix, keys[i], kCGImageMetadataTypeString);
                set_value(k, vals[i]);
                kid(t, k);
                CFRelease(k);
            }
        }
        free(keys);
    } else if (id == CFStringGetTypeID() || id == CFNumberGetTypeID() || id == CFBooleanGetTypeID()) {
        if (t->type == kCGImageMetadataTypeDefault) t->type = kCGImageMetadataTypeString;
        t->value = CFRetain(v);
    } else {
        return false;
    }
    return true;
}

static CFStringRef standard_prefix(CFStringRef ns) {
    for (size_t i = 0; i < NSTANDARD; i++) {
        CFStringRef n = str(standard[i].ns);
        bool same = CFEqual(n, ns);
        CFRelease(n);
        if (same) return str(standard[i].prefix);
    }
    return NULL;
}

CGImageMetadataTagRef CGImageMetadataTagCreate(CFStringRef xmlns, CFStringRef prefix, CFStringRef name,
                                               CGImageMetadataType type, CFTypeRef value) {
    if (!xmlns || !name || !value) return NULL;
    CFStringRef p = prefix ? CFRetain(prefix) : standard_prefix(xmlns);
    if (!p) return NULL;
    Tag *t = tag_new(xmlns, p, name, type);
    CFRelease(p);
    if (!set_value(t, value)) {
        CFRelease(t);
        return NULL;
    }
    return t;
}

CFStringRef CGImageMetadataTagCopyNamespace(CGImageMetadataTagRef tag) {
    return tag && ((Tag *)tag)->ns ? CFRetain(((Tag *)tag)->ns) : NULL;
}
CFStringRef CGImageMetadataTagCopyPrefix(CGImageMetadataTagRef tag) {
    return tag && ((Tag *)tag)->prefix ? CFRetain(((Tag *)tag)->prefix) : NULL;
}
CFStringRef CGImageMetadataTagCopyName(CGImageMetadataTagRef tag) {
    return tag && ((Tag *)tag)->name ? CFRetain(((Tag *)tag)->name) : NULL;
}
CGImageMetadataType CGImageMetadataTagGetType(CGImageMetadataTagRef tag) {
    return tag ? ((Tag *)tag)->type : kCGImageMetadataTypeInvalid;
}

CFTypeRef CGImageMetadataTagCopyValue(CGImageMetadataTagRef tag) {
    Tag *t = (Tag *)tag;
    if (!t) return NULL;
    if (t->value) return CFRetain(t->value);
    if (!t->kids) return NULL;
    if (t->type != kCGImageMetadataTypeStructure) return CFArrayCreateCopy(NULL, t->kids);
    CFMutableDictionaryRef d = dict_new();
    for (CFIndex i = 0; i < CFArrayGetCount(t->kids); i++) {
        Tag *k = (Tag *)CFArrayGetValueAtIndex(t->kids, i);
        CFDictionarySetValue(d, k->name, k);
    }
    return d;
}

CFArrayRef CGImageMetadataTagCopyQualifiers(CGImageMetadataTagRef tag) {
    (void)tag;   /* qualifiers are not kept */
    return NULL;
}

CGMutableImageMetadataRef CGImageMetadataCreateMutable(void) { return meta_new(); }

CGMutableImageMetadataRef CGImageMetadataCreateMutableCopy(CGImageMetadataRef metadata) {
    Meta *from = (Meta *)metadata;
    if (!from) return NULL;
    Meta *m = meta_new();
    CFArrayAppendArray(m->tags, from->tags, CFRangeMake(0, CFArrayGetCount(from->tags)));
    CFRelease(m->spaces);
    m->spaces = CFDictionaryCreateMutableCopy(NULL, 0, from->spaces);
    return m;
}

CFArrayRef CGImageMetadataCopyTags(CGImageMetadataRef metadata) {
    Meta *m = (Meta *)metadata;
    if (!m) return NULL;
    return CFArrayCreateCopy(NULL, m->tags);
}

/* ---- paths: "prefix:name", ".prefix:field", "[index]" */
typedef struct { CFStringRef prefix, name; long index; } Step;

static int steps_of(CFStringRef path, Step *s, int max) {
    char buf[1024];
    if (!path || !CFStringGetCString(path, buf, sizeof buf, kCFStringEncodingUTF8)) return 0;
    int n = 0;
    char *p = buf;
    while (*p && n < max) {
        s[n] = (Step){ NULL, NULL, -1 };
        if (*p == '[') {
            char *end;
            s[n].index = strtol(p + 1, &end, 10);
            if (*end != ']' || s[n].index < 0) break;
            p = end + 1;
        } else {
            char *part = p;
            while (*p && *p != '.' && *p != '[') p++;
            char save = *p;
            *p = 0;
            char *colon = strchr(part, ':');
            if (colon) {
                *colon = 0;
                s[n].prefix = str(part);
                s[n].name = str(colon + 1);
            } else {
                s[n].name = str(part);
            }
            *p = save;
        }
        n++;
        if (*p == '.') p++;
    }
    return n;
}

static void steps_free(Step *s, int n) {
    for (int i = 0; i < n; i++) {
        if (s[i].prefix) CFRelease(s[i].prefix);
        if (s[i].name) CFRelease(s[i].name);
    }
}

static CFIndex position(CFArrayRef list, const Step *s) {
    CFIndex n = list ? CFArrayGetCount(list) : 0;
    if (s->index >= 0) return s->index < n ? s->index : -1;
    for (CFIndex i = 0; i < n; i++) {
        const Tag *t = CFArrayGetValueAtIndex(list, i);
        if (CFEqual(t->name, s->name) && (!s->prefix || (t->prefix && CFEqual(t->prefix, s->prefix)))) return i;
    }
    return -1;
}

static Tag *walk(Meta *m, Tag *parent, const Step *s, int n) {
    CFArrayRef list = parent ? parent->kids : m->tags;
    Tag *t = NULL;
    for (int i = 0; i < n; i++) {
        CFIndex at = position(list, &s[i]);
        if (at < 0) return NULL;
        t = (Tag *)CFArrayGetValueAtIndex(list, at);
        list = t->kids;
    }
    return t;
}

CGImageMetadataTagRef CGImageMetadataCopyTagWithPath(CGImageMetadataRef metadata, CGImageMetadataTagRef parent,
                                                     CFStringRef path) {
    Step s[16];
    int n = steps_of(path, s, 16);
    Tag *t = metadata && n ? walk((Meta *)metadata, (Tag *)parent, s, n) : NULL;
    steps_free(s, n);
    return t ? (CGImageMetadataTagRef)CFRetain(t) : NULL;
}

CFStringRef CGImageMetadataCopyStringValueWithPath(CGImageMetadataRef metadata, CGImageMetadataTagRef parent,
                                                   CFStringRef path) {
    Tag *t = (Tag *)CGImageMetadataCopyTagWithPath(metadata, parent, path);
    if (!t) return NULL;
    Tag *v = t;
    /* a list of alternatives answers with its first item */
    if (t->type == kCGImageMetadataTypeAlternateText && t->kids && CFArrayGetCount(t->kids))
        v = (Tag *)CFArrayGetValueAtIndex(t->kids, 0);
    CFStringRef r = NULL;
    if (v->value)
        r = CFGetTypeID(v->value) == CFStringGetTypeID() ? CFStringCreateCopy(NULL, v->value)
            : CFGetTypeID(v->value) == CFBooleanGetTypeID()
                ? CFRetain(CFBooleanGetValue(v->value) ? CFSTR("True") : CFSTR("False"))
                : CFStringCreateWithFormat(NULL, NULL, CFSTR("%@"), v->value);
    CFRelease(t);
    return r;
}

bool CGImageMetadataRegisterNamespaceForPrefix(CGMutableImageMetadataRef metadata, CFStringRef xmlns, CFStringRef prefix,
                                               CFErrorRef *err) {
    Meta *m = (Meta *)metadata;
    if (err) *err = NULL;
    CFStringRef old = m && prefix ? CFDictionaryGetValue(m->spaces, prefix) : NULL;
    if (!m || !xmlns || !prefix) {
        if (err) *err = CFErrorCreate(NULL, CFSTR("kCFErrorDomainCGImageMetadata"), kCGImageMetadataErrorBadArgument, NULL);
        return false;
    }
    /* a prefix already taken: macOS answers true and the first namespace stays */
    if (!old) CFDictionarySetValue(m->spaces, prefix, xmlns);
    return true;
}

/* finds the place for the last step, making structures on the way; NULL when a namespace is unknown */
static CFMutableArrayRef place(Meta *m, Tag *parent, const Step *s, int n) {
    if (parent && !parent->kids) parent->kids = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    CFMutableArrayRef list = parent ? parent->kids : m->tags;
    for (int i = 0; i + 1 < n; i++) {
        CFIndex at = position(list, &s[i]);
        Tag *t;
        if (at >= 0) {
            t = (Tag *)CFArrayGetValueAtIndex(list, at);
        } else {
            CFStringRef ns = s[i].prefix ? CFDictionaryGetValue(m->spaces, s[i].prefix) : NULL;
            if (!ns) return NULL;
            t = tag_new(ns, s[i].prefix, s[i].name, kCGImageMetadataTypeStructure);
            CFArrayAppendValue(list, t);
            CFRelease(t);
        }
        if (!t->kids) t->kids = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
        list = t->kids;
    }
    return list;
}

bool CGImageMetadataSetTagWithPath(CGMutableImageMetadataRef metadata, CGImageMetadataTagRef parent, CFStringRef path,
                                   CGImageMetadataTagRef tag) {
    Meta *m = (Meta *)metadata;
    Step s[16];
    int n = steps_of(path, s, 16);
    bool ok = false;
    CFMutableArrayRef list = m && tag && n ? place(m, (Tag *)parent, s, n) : NULL;
    if (list) {
        CFIndex at = position(list, &s[n - 1]);
        if (at >= 0) CFArraySetValueAtIndex(list, at, tag);
        else CFArrayAppendValue(list, tag);
        ok = true;
    }
    steps_free(s, n);
    return ok;
}

bool CGImageMetadataSetValueWithPath(CGMutableImageMetadataRef metadata, CGImageMetadataTagRef parent, CFStringRef path,
                                     CFTypeRef value) {
    Meta *m = (Meta *)metadata;
    Step s[16];
    int n = steps_of(path, s, 16);
    bool ok = false;
    CFMutableArrayRef list = m && value && n ? place(m, (Tag *)parent, s, n) : NULL;
    if (list) {
        CFIndex at = position(list, &s[n - 1]);
        if (at >= 0) {
            ok = set_value((Tag *)CFArrayGetValueAtIndex(list, at), value);
        } else {
            CFStringRef ns = s[n - 1].prefix ? CFDictionaryGetValue(m->spaces, s[n - 1].prefix) : NULL;
            if (ns) {
                Tag *t = tag_new(ns, s[n - 1].prefix, s[n - 1].name, kCGImageMetadataTypeDefault);
                ok = set_value(t, value);
                if (ok) CFArrayAppendValue(list, t);
                CFRelease(t);
            }
        }
    }
    steps_free(s, n);
    return ok;
}

bool CGImageMetadataRemoveTagWithPath(CGMutableImageMetadataRef metadata, CGImageMetadataTagRef parent, CFStringRef path) {
    Meta *m = (Meta *)metadata;
    Step s[16];
    int n = steps_of(path, s, 16);
    bool ok = false;
    if (m && n) {
        Tag *up = n > 1 ? walk(m, (Tag *)parent, s, n - 1) : (Tag *)parent;
        CFMutableArrayRef list = up ? up->kids : n == 1 ? m->tags : NULL;
        CFIndex at = position(list, &s[n - 1]);
        if (at >= 0) {
            CFArrayRemoveValueAtIndex(list, at);
            ok = true;
        }
    }
    steps_free(s, n);
    return ok;
}

static bool enumerate(CFArrayRef list, CFStringRef path, bool array, bool recursive, CGImageMetadataTagBlock block) {
    for (CFIndex i = 0; list && i < CFArrayGetCount(list); i++) {
        Tag *t = (Tag *)CFArrayGetValueAtIndex(list, i);
        CFStringRef p;
        /* the items of a text in several languages are named by language; we keep only the default one */
        if (array && CFEqual(t->name, CFSTR("[x-default]"))) p = CFStringCreateWithFormat(NULL, NULL, CFSTR("%@[x-default]"), path);
        else if (array) p = CFStringCreateWithFormat(NULL, NULL, CFSTR("%@[%ld]"), path, (long)i);
        else if (path) p = CFStringCreateWithFormat(NULL, NULL, CFSTR("%@.%@:%@"), path, t->prefix, t->name);
        else p = CFStringCreateWithFormat(NULL, NULL, CFSTR("%@:%@"), t->prefix, t->name);
        bool more = block(p, (CGImageMetadataTagRef)t);
        if (more && recursive)
            more = enumerate(t->kids, p, t->type != kCGImageMetadataTypeStructure, recursive, block);
        CFRelease(p);
        if (!more) return false;
    }
    return true;
}

void CGImageMetadataEnumerateTagsUsingBlock(CGImageMetadataRef metadata, CFStringRef rootPath, CFDictionaryRef options,
                                            CGImageMetadataTagBlock block) {
    Meta *m = (Meta *)metadata;
    if (!m || !block) return;
    CFTypeRef r = options ? CFDictionaryGetValue(options, kCGImageMetadataEnumerateRecursively) : NULL;
    bool recursive = r == kCFBooleanTrue;
    if (!rootPath || !CFStringGetLength(rootPath)) {
        enumerate(m->tags, NULL, false, recursive, block);
        return;
    }
    Tag *t = (Tag *)CGImageMetadataCopyTagWithPath(metadata, NULL, rootPath);
    if (t) {
        enumerate(t->kids, rootPath, t->type != kCGImageMetadataTypeStructure, recursive, block);
        CFRelease(t);
    }
}

/* ---- image properties and tags */
static CFStringRef property_path(CFStringRef dictionary, CFStringRef property) {
    const char *prefix = CFEqual(dictionary, kCGImagePropertyTIFFDictionary) ? "tiff"
                       : CFEqual(dictionary, kCGImagePropertyExifDictionary) ? "exif"
                       : CFEqual(dictionary, kCGImagePropertyGPSDictionary) ? "exif"
                       : CFEqual(dictionary, kCGImagePropertyIPTCDictionary) ? "photoshop" : NULL;
    if (!prefix) return NULL;
    CFStringRef name = property;
    if (CFEqual(dictionary, kCGImagePropertyGPSDictionary))
        return CFStringCreateWithFormat(NULL, NULL, CFSTR("exif:GPS%@"), property);
    if (CFEqual(dictionary, kCGImagePropertyIPTCDictionary)) {
        if (CFEqual(property, kCGImagePropertyIPTCCaptionAbstract)) return CFSTR("dc:description");
        if (CFEqual(property, kCGImagePropertyIPTCObjectName)) return CFSTR("dc:title");
        if (CFEqual(property, kCGImagePropertyIPTCKeywords)) return CFSTR("dc:subject");
    }
    return CFStringCreateWithFormat(NULL, NULL, CFSTR("%s:%@"), prefix, name);
}

CGImageMetadataTagRef CGImageMetadataCopyTagMatchingImageProperty(CGImageMetadataRef metadata, CFStringRef dictionary,
                                                                  CFStringRef property) {
    if (!metadata || !dictionary || !property) return NULL;
    CFStringRef path = property_path(dictionary, property);
    if (!path) return NULL;
    CGImageMetadataTagRef t = CGImageMetadataCopyTagWithPath(metadata, NULL, path);
    CFRelease(path);
    return t;
}

bool CGImageMetadataSetValueMatchingImageProperty(CGMutableImageMetadataRef metadata, CFStringRef dictionary,
                                                  CFStringRef property, CFTypeRef v) {
    if (!metadata || !dictionary || !property || !v) return false;
    CFStringRef path = property_path(dictionary, property);
    if (!path) return false;
    bool ok = CGImageMetadataSetValueWithPath(metadata, NULL, path, v);
    CFRelease(path);
    return ok;
}

/* the tags of a file carry text: numbers are written out, in arrays too */
static CFTypeRef as_text(CFTypeRef v) {
    if (CFGetTypeID(v) == CFNumberGetTypeID()) return CFStringCreateWithFormat(NULL, NULL, CFSTR("%@"), v);
    if (CFGetTypeID(v) != CFArrayGetTypeID()) return CFRetain(v);
    CFMutableArrayRef a = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    for (CFIndex i = 0; i < CFArrayGetCount(v); i++) {
        CFTypeRef item = as_text(CFArrayGetValueAtIndex(v, i));
        CFArrayAppendValue(a, item);
        CFRelease(item);
    }
    return a;
}

CGImageMetadataRef metadata_from_properties(CFDictionaryRef props) {
    Meta *m = meta_new();
    const CFStringRef dicts[] = { kCGImagePropertyTIFFDictionary, kCGImagePropertyExifDictionary,
                                  kCGImagePropertyGPSDictionary, kCGImagePropertyIPTCDictionary };
    for (int i = 0; i < 4; i++) {
        CFDictionaryRef d = CFDictionaryGetValue(props, dicts[i]);
        if (!d) continue;
        CFIndex n = CFDictionaryGetCount(d);
        const void **keys = malloc(sizeof *keys * (size_t)(2 * n + 1)), **vals = keys + n;
        CFDictionaryGetKeysAndValues(d, keys, vals);
        for (CFIndex k = 0; k < n; k++) {
            CFTypeRef text = as_text(vals[k]);
            CGImageMetadataSetValueMatchingImageProperty(m, dicts[i], keys[k], text);
            CFRelease(text);
        }
        free(keys);
    }
    if (!CFArrayGetCount(m->tags)) {
        CFRelease(m);
        return NULL;
    }
    return m;
}

/* ---- XMP written */
static void put(Buf *b, const char *s) { buf_add(b, s, strlen(s)); }

static void put_text(Buf *b, CFTypeRef v) {
    CFStringRef s = CFGetTypeID(v) == CFStringGetTypeID() ? CFRetain(v)
                    : CFGetTypeID(v) == CFBooleanGetTypeID() ? CFRetain(CFBooleanGetValue(v) ? CFSTR("True") : CFSTR("False"))
                                                             : CFStringCreateWithFormat(NULL, NULL, CFSTR("%@"), v);
    CFIndex max = CFStringGetMaximumSizeForEncoding(CFStringGetLength(s), kCFStringEncodingUTF8) + 1;
    char *c = malloc((size_t)max);
    if (CFStringGetCString(s, c, max, kCFStringEncodingUTF8))
        for (char *p = c; *p; p++) {
            if (*p == '&') put(b, "&amp;");
            else if (*p == '<') put(b, "&lt;");
            else if (*p == '>') put(b, "&gt;");
            else if (*p == '"') put(b, "&quot;");
            else buf_add(b, p, 1);
        }
    free(c);
    CFRelease(s);
}

static void put_body(Buf *b, const Tag *t);

/* XMP keeps these three as text in several languages: a plain string is written as the default one */
static bool language_text(const Tag *t) {
    if (!t->value || !t->prefix || CFGetTypeID(t->value) != CFStringGetTypeID()) return false;
    return (CFEqual(t->prefix, CFSTR("exif")) && CFEqual(t->name, CFSTR("UserComment"))) ||
           (CFEqual(t->prefix, CFSTR("dc")) && (CFEqual(t->name, CFSTR("title")) || CFEqual(t->name, CFSTR("description"))));
}

static void put_tag(Buf *b, const Tag *t) {
    if (t->prefix && CFEqual(t->prefix, CFSTR("iio"))) return;
    if (language_text(t)) {
        put(b, "<");
        put_text(b, t->prefix);
        put(b, ":");
        put_text(b, t->name);
        put(b, ">\n<rdf:Alt>\n<rdf:li xml:lang=\"x-default\">");
        put_text(b, t->value);
        put(b, "</rdf:li>\n</rdf:Alt>\n</");
        put_text(b, t->prefix);
        put(b, ":");
        put_text(b, t->name);
        put(b, ">\n");
        return;
    }
    put(b, "<");
    put_text(b, t->prefix);
    put(b, ":");
    put_text(b, t->name);
    put(b, t->type == kCGImageMetadataTypeStructure ? " rdf:parseType=\"Resource\">" : ">");
    put_body(b, t);
    put(b, "</");
    put_text(b, t->prefix);
    put(b, ":");
    put_text(b, t->name);
    put(b, ">\n");
}

static void put_body(Buf *b, const Tag *t) {
    if (t->value) {
        put_text(b, t->value);
        return;
    }
    if (t->type == kCGImageMetadataTypeStructure) {
        for (CFIndex i = 0; t->kids && i < CFArrayGetCount(t->kids); i++) put_tag(b, CFArrayGetValueAtIndex(t->kids, i));
        return;
    }
    const char *kind = t->type == kCGImageMetadataTypeArrayUnordered ? "Bag"
                     : t->type == kCGImageMetadataTypeArrayOrdered ? "Seq" : "Alt";
    put(b, "\n<rdf:");
    put(b, kind);
    put(b, ">\n");
    for (CFIndex i = 0; t->kids && i < CFArrayGetCount(t->kids); i++) {
        const Tag *k = CFArrayGetValueAtIndex(t->kids, i);
        put(b, t->type == kCGImageMetadataTypeAlternateText ? "<rdf:li xml:lang=\"x-default\"" : "<rdf:li");
        put(b, k->type == kCGImageMetadataTypeStructure ? " rdf:parseType=\"Resource\">" : ">");
        put_body(b, k);
        put(b, "</rdf:li>\n");
    }
    put(b, "</rdf:");
    put(b, kind);
    put(b, ">\n");
}

static void collect_spaces(CFArrayRef list, CFMutableDictionaryRef into) {
    for (CFIndex i = 0; list && i < CFArrayGetCount(list); i++) {
        const Tag *t = CFArrayGetValueAtIndex(list, i);
        if (t->prefix && t->ns) CFDictionarySetValue(into, t->prefix, t->ns);
        collect_spaces(t->kids, into);
    }
}

CFDataRef CGImageMetadataCreateXMPData(CGImageMetadataRef metadata, CFDictionaryRef options) {
    (void)options;
    const Meta *m = (const Meta *)metadata;
    if (!m) return NULL;
    Buf b = { 0 };
    put(&b, "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\" x:xmptk=\"XMP Core 6.0.0\">\n <rdf:RDF xmlns:rdf=\"" RDF "\">\n"
            "  <rdf:Description rdf:about=\"\"");
    CFMutableDictionaryRef spaces = dict_new();
    collect_spaces(m->tags, spaces);
    CFIndex n = CFDictionaryGetCount(spaces);
    const void **keys = malloc(sizeof *keys * (size_t)(2 * n + 1)), **vals = keys + n;
    CFDictionaryGetKeysAndValues(spaces, keys, vals);
    for (CFIndex i = 0; i < n; i++) {
        put(&b, "\n    xmlns:");
        put_text(&b, keys[i]);
        put(&b, "=\"");
        put_text(&b, vals[i]);
        put(&b, "\"");
    }
    free(keys);
    CFRelease(spaces);
    put(&b, ">\n");
    for (CFIndex i = 0; i < CFArrayGetCount(m->tags); i++) put_tag(&b, CFArrayGetValueAtIndex(m->tags, i));
    put(&b, "  </rdf:Description>\n </rdf:RDF>\n</x:xmpmeta>\n");
    CFDataRef d = b.failed ? NULL : CFDataCreate(NULL, b.p, (CFIndex)b.len);
    free(b.p);
    return d;
}

/* ---- XMP read */
#define DEPTH 32
typedef struct {
    Meta *m;
    XML_Parser parser;
    Tag *stack[DEPTH];
    int depth;        /* open tags */
    int descriptions; /* inside rdf:Description directly */
    Buf text;
    bool bad;
} Xmp;

/* expat answers "namespace|name|prefix" */
static Tag *tag_of(Xmp *x, const char *triplet, CGImageMetadataType type) {
    char buf[1024];
    strlcpy(buf, triplet, sizeof buf);
    char *name = strchr(buf, '|');
    if (!name) return NULL;
    *name++ = 0;
    char *prefix = strchr(name, '|');
    if (prefix) *prefix++ = 0;
    CFStringRef ns = str(buf), n = str(name), p = prefix ? str(prefix) : standard_prefix(ns);
    Tag *t = ns && n && p ? tag_new(ns, p, n, type) : NULL;
    if (t) CFDictionarySetValue(x->m->spaces, p, ns);
    if (ns) CFRelease(ns);
    if (n) CFRelease(n);
    if (p) CFRelease(p);
    return t;
}

static void add_tag(Xmp *x, Tag *t) {
    if (x->depth) kid(x->stack[x->depth - 1], t);
    else CFArrayAppendValue(x->m->tags, t);
}

static void start(void *user, const XML_Char *name, const XML_Char **atts) {
    Xmp *x = user;
    x->text.len = 0;
    bool rdf = !strncmp(name, RDF "|", strlen(RDF) + 1);
    const char *local = rdf ? name + strlen(RDF) + 1 : "";
    Tag *top = x->depth ? x->stack[x->depth - 1] : NULL;
    if (rdf && !strncmp(local, "Description", 11)) {
        x->descriptions++;
        if (top) top->type = kCGImageMetadataTypeStructure;
        /* simple values written as attributes */
        for (int i = 0; atts[i]; i += 2) {
            if (!strncmp(atts[i], RDF "|", strlen(RDF) + 1)) continue;
            Tag *t = tag_of(x, atts[i], kCGImageMetadataTypeString);
            if (!t) continue;
            CFStringRef v = str(atts[i + 1]);
            if (v) {
                set_value(t, v);
                CFRelease(v);
                add_tag(x, t);
            }
            CFRelease(t);
        }
        return;
    }
    if (rdf && (!strncmp(local, "Seq", 3) || !strncmp(local, "Bag", 3) || !strncmp(local, "Alt", 3))) {
        if (top) top->type = local[0] == 'S' ? kCGImageMetadataTypeArrayOrdered
                           : local[0] == 'B' ? kCGImageMetadataTypeArrayUnordered : kCGImageMetadataTypeAlternateArray;
        return;
    }
    if (!x->descriptions) return;   /* xmpmeta and RDF themselves */
    Tag *t = NULL;
    if (rdf && !strncmp(local, "li", 2) && top) {
        CFStringRef n = CFStringCreateWithFormat(NULL, NULL, CFSTR("[%ld]"),
                                                 (long)(top->kids ? CFArrayGetCount(top->kids) : 0));
        t = tag_new(top->ns, top->prefix, n, kCGImageMetadataTypeString);
        CFRelease(n);
    } else if (!rdf) {
        t = tag_of(x, name, kCGImageMetadataTypeString);
    }
    for (int i = 0; t && atts[i]; i += 2) {
        if (!strncmp(atts[i], "http://www.w3.org/XML/1998/namespace|lang", 40) && top)
        {
            top->type = kCGImageMetadataTypeAlternateText;
            if (!strcmp(atts[i + 1], "x-default")) {
                CFRelease(t->name);
                t->name = CFSTR("[x-default]");
            }
        }
        if (!strncmp(atts[i], RDF "|parseType", strlen(RDF) + 10)) t->type = kCGImageMetadataTypeStructure;
    }
    if (!t || x->depth >= DEPTH) {
        if (t) CFRelease(t);
        x->bad = true;
        XML_StopParser(x->parser, XML_FALSE);
        return;
    }
    add_tag(x, t);
    x->stack[x->depth++] = t;
    CFRelease(t);
}

static void end(void *user, const XML_Char *name) {
    Xmp *x = user;
    bool rdf = !strncmp(name, RDF "|", strlen(RDF) + 1);
    const char *local = rdf ? name + strlen(RDF) + 1 : "";
    if (rdf && !strncmp(local, "Description", 11)) {
        x->descriptions--;
    } else if (!x->depth || (rdf && strncmp(local, "li", 2))) {
        /* a container or the envelope */
    } else {
        Tag *t = x->stack[--x->depth];
        if (!t->kids && !container_type(t->type)) {
            CFStringRef v = CFStringCreateWithBytes(NULL, x->text.p ? x->text.p : (const uint8_t *)"",
                                                    (CFIndex)x->text.len, kCFStringEncodingUTF8, false);
            if (v) {
                set_value(t, v);
                CFRelease(v);
            }
        }
    }
    x->text.len = 0;
}

static void characters(void *user, const XML_Char *s, int len) {
    Xmp *x = user;
    buf_add(&x->text, s, (size_t)len);
}

CGImageMetadataRef CGImageMetadataCreateFromXMPData(CFDataRef data) {
    if (!data) return NULL;
    Xmp x = { .m = meta_new() };
    x.parser = XML_ParserCreateNS(NULL, '|');
    XML_SetReturnNSTriplet(x.parser, 1);
    XML_SetUserData(x.parser, &x);
    XML_SetElementHandler(x.parser, start, end);
    XML_SetCharacterDataHandler(x.parser, characters);
    bool ok = XML_Parse(x.parser, (const char *)CFDataGetBytePtr(data), (int)CFDataGetLength(data), 1) == XML_STATUS_OK;
    XML_ParserFree(x.parser);
    free(x.text.p);
    if (!ok || x.bad || !CFArrayGetCount(x.m->tags)) {
        CFRelease(x.m);
        return NULL;
    }
    /* macOS marks what came out of a packet; the mark itself is never written */
    CGImageMetadataRegisterNamespaceForPrefix(x.m, CFSTR("http://ns.apple.com/ImageIO/1.0/"), CFSTR("iio"), NULL);
    CGImageMetadataSetValueWithPath(x.m, NULL, CFSTR("iio:hasXMP"), CFSTR("True"));
    return x.m;
}
