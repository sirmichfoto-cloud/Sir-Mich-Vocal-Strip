// Gives the keyboard focus back to the host (DAW) after the user clicks in the plug-in's web view,
// so transport keys such as the space bar keep working in Cubase / Logic.
#import <Cocoa/Cocoa.h>

namespace sm
{
void returnKeyboardFocusToHost (void* nativeHandle)
{
    auto* view = (__bridge NSView*) nativeHandle;
    if (view == nil) return;
    NSWindow* window = [view window];
    if (window == nil) return;
    NSView* host = [view superview];
    if (host != nil && [host acceptsFirstResponder])
        [window makeFirstResponder: host];
    else
        [window makeFirstResponder: nil];
}
}
