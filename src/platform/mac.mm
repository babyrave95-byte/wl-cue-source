#include "platform/mac.h"
#import <AppKit/AppKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#import <objc/runtime.h>

namespace mac {

void stay_awake() {
    static id<NSObject> activity = nil;
    if (!activity)
        activity = [[NSProcessInfo processInfo] beginActivityWithOptions:NSActivityUserInitiated | NSActivityLatencyCritical
                                                                  reason:@"Show playback"];
}

static NSArray<UTType*>* types(const std::vector<std::string>& extensions) {
    NSMutableArray<UTType*>* list = [NSMutableArray array];
    for (const auto& e : extensions)
        if (UTType* t = [UTType typeWithFilenameExtension:@(e.c_str())]) [list addObject:t];
    return list;
}

std::vector<std::string> open_files(const char* title, const std::vector<std::string>& extensions, bool multiple) {
    std::vector<std::string> out;
    @autoreleasepool {
        NSWindow* before = NSApp.keyWindow;
        NSOpenPanel* p = [NSOpenPanel openPanel];
        p.message = @(title);
        p.canChooseFiles = YES;
        p.canChooseDirectories = NO;
        p.allowsMultipleSelection = multiple;
        if (!extensions.empty()) p.allowedContentTypes = types(extensions);
        if ([p runModal] == NSModalResponseOK)
            for (NSURL* u in p.URLs) if (u.path) out.push_back(u.path.UTF8String);
        [before makeKeyAndOrderFront:nil];
    }
    return out;
}

std::string save_file(const char* title, const std::string& suggested) {
    std::string out;
    @autoreleasepool {
        NSWindow* before = NSApp.keyWindow;
        NSSavePanel* p = [NSSavePanel savePanel];
        p.message = @(title);
        p.nameFieldStringValue = @(suggested.c_str());
        p.allowedContentTypes = types({"wlcue"});      // panelen lägger till ändelsen själv och frågar om filen redan finns
        p.canCreateDirectories = YES;
        if ([p runModal] == NSModalResponseOK && p.URL.path) out = p.URL.path.UTF8String;
        [before makeKeyAndOrderFront:nil];
    }
    return out;
}

static char output_mark; // märker utgångarnas fönster

void make_output_window(void* ns_window) {
    NSWindow* w = (__bridge NSWindow*)ns_window;
    if (!w) return;
    w.level = NSScreenSaverWindowLevel;
    w.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorStationary |
                           NSWindowCollectionBehaviorIgnoresCycle | NSWindowCollectionBehaviorFullScreenAuxiliary;
    w.hidesOnDeactivate = NO;
    w.hasShadow = NO;
    // Bildens värden ska gå orörda till skärmen, som på Windows. Annars räknar macOS om dem efter skärmens färgprofil.
    if (w.screen.colorSpace) w.colorSpace = w.screen.colorSpace;
    objc_setAssociatedObject(w, &output_mark, @YES, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    // SDL:s fönsterklass svarar ja på frågan om fönstret får ta tangentbordet. Svaret ändras i klassen, men bara för
    // fönster med märket. Fönstrets egen klass får inte bytas: SDL observerar fönstret, och då kraschar det när det stängs.
    static bool done = false;
    if (done) return;
    done = true;
    const SEL questions[] = {@selector(canBecomeKeyWindow), @selector(canBecomeMainWindow)};
    for (SEL q : questions) {
        Class c = [w class]; // den riktiga klassen, inte den som observationen lägger emellan
        Method m = class_getInstanceMethod(c, q);
        BOOL (*before)(id, SEL) = reinterpret_cast<BOOL (*)(id, SEL)>(method_getImplementation(m));
        IMP now = imp_implementationWithBlock(^BOOL(NSWindow* self) {
            return objc_getAssociatedObject(self, &output_mark) ? NO : before(self, q);
        });
        if (!class_addMethod(c, q, now, method_getTypeEncoding(m))) method_setImplementation(class_getInstanceMethod(c, q), now);
    }
}

}
