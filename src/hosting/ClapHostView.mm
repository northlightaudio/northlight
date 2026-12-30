#include "hosting/ClapHostView.h"

#import <AppKit/AppKit.h>

// Built without ARC, like JUCE's own Objective-C++.
#if __has_feature(objc_arc)
#error "ClapHostView.mm releases its view by hand"
#endif

namespace northlight::hosting
{

void* createClapHostView(int width, int height)
{
    return [[NSView alloc] initWithFrame:NSMakeRect(0, 0, width, height)];
}

void releaseClapHostView(void* view)
{
    [static_cast<NSView*>(view) release];
}

} // namespace northlight::hosting
