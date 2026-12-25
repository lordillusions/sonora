#include "app/WindowChrome.h"
#include "gfx/Brand.h"

#import <AppKit/AppKit.h>

// A native title-bar accessory keeps the document title and transport controls independent.
@interface SonoraWebsiteButton : NSButton
@end

@implementation SonoraWebsiteButton
- (void)resetCursorRects
{
    [self addCursorRect:self.bounds cursor:NSCursor.pointingHandCursor];
}

- (void)openWebsite:(id)sender
{
    (void) sender;
    juce::URL(sonora::gfx::brand::websiteUrl).launchInDefaultBrowser();
}
@end

namespace sonora::app
{
static void updateWebsiteLink(NSWindow* window, juce::Colour background)
{
    if (window == nil) return;
    SonoraWebsiteButton* link = nil;
    for (NSTitlebarAccessoryViewController* item in window.titlebarAccessoryViewControllers)
        if ([item.view isKindOfClass:SonoraWebsiteButton.class])
        {
            link = (SonoraWebsiteButton*) item.view;
            break;
        }
    if (link == nil)
    {
        link = [[SonoraWebsiteButton alloc] initWithFrame:NSMakeRect(0, 0, 130, 22)];
        link.bordered = NO;
        link.target = link;
        link.action = @selector(openWebsite:);
        link.toolTip = [NSString stringWithUTF8String:gfx::brand::websiteUrl];
        link.accessibilityLabel = @"Open sonoradaw.com in your browser";
        auto* accessory = [[NSTitlebarAccessoryViewController alloc] init];
        accessory.layoutAttribute = NSLayoutAttributeRight;
        accessory.view = link;
        [window addTitlebarAccessoryViewController:accessory];
    }
    NSString* domain = [NSString stringWithUTF8String:gfx::brand::websiteLabel];
    NSColor* ink = background.getPerceivedBrightness() < 0.46f ? NSColor.whiteColor : NSColor.blackColor;
    link.attributedTitle = [[NSAttributedString alloc] initWithString:[domain stringByAppendingString:@" ↗"]
        attributes:@{NSFontAttributeName: [NSFont systemFontOfSize:12 weight:NSFontWeightSemibold],
                     NSForegroundColorAttributeName: ink}];
}

void blendWindowTitleBar(juce::Component& component, juce::Colour colour)
{
    if (auto* peer = component.getPeer())
    {
        auto* view = (__bridge NSView*) peer->getNativeHandle();
        auto* window = view.window;
        window.titlebarAppearsTransparent = YES;
        window.backgroundColor = [NSColor colorWithSRGBRed:colour.getFloatRed()
                                                    green:colour.getFloatGreen()
                                                     blue:colour.getFloatBlue()
                                                    alpha:1.0];
        if (@available(macOS 11.0, *)) window.titlebarSeparatorStyle = NSTitlebarSeparatorStyleNone;
        updateWebsiteLink(window, colour);
    }
}
}
