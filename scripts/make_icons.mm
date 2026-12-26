// Generates Tide's macOS app icon (resources/icons/Tide.icns) and Chrome extension icons
// (extensions/tide-chrome/icons/icon-{16,32,48,128}.png) using AppKit/CoreGraphics.
//
// Build & run via: scripts/make_icons.sh
#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>

static NSImage* renderIcon(int pixelSize, BOOL macSquircleMargin) {
    CGFloat size = (CGFloat)pixelSize;
    NSBitmapImageRep* rep = [[NSBitmapImageRep alloc]
        initWithBitmapDataPlanes:NULL
                      pixelsWide:pixelSize
                      pixelsHigh:pixelSize
                   bitsPerSample:8
                 samplesPerPixel:4
                        hasAlpha:YES
                        isPlanar:NO
                  colorSpaceName:NSCalibratedRGBColorSpace
                     bytesPerRow:0
                    bitsPerPixel:0];
    rep.size = NSMakeSize(size, size);

    NSGraphicsContext* nsCtx = [NSGraphicsContext graphicsContextWithBitmapImageRep:rep];
    [NSGraphicsContext saveGraphicsState];
    [NSGraphicsContext setCurrentContext:nsCtx];

    CGContextRef ctx = nsCtx.CGContext;
    CGContextSetAllowsAntialiasing(ctx, true);
    CGContextSetShouldAntialias(ctx, true);
    CGContextSetInterpolationQuality(ctx, kCGInterpolationHigh);
    CGContextClearRect(ctx, CGRectMake(0, 0, size, size));

    // macOS HIG icon canvas has ~10% transparent padding around the squircle body.
    // Extension toolbar icons fill nearly the full square for legibility at 16px.
    CGFloat inset = macSquircleMargin ? size * 0.095 : size * 0.03;
    CGRect bodyRect = CGRectMake(inset, inset, size - inset * 2.0, size - inset * 2.0);
    CGFloat cornerRadius = bodyRect.size.width * 0.2237;

    CGPathRef squirclePath = CGPathCreateWithRoundedRect(bodyRect, cornerRadius, cornerRadius, NULL);

    if (macSquircleMargin && pixelSize >= 64) {
        CGContextSaveGState(ctx);
        CGColorRef shadowColor = CGColorCreateGenericRGB(0.0, 0.0, 0.0, 0.28);
        CGContextSetShadowWithColor(ctx, CGSizeMake(0, -size * 0.018), size * 0.035, shadowColor);
        CGColorRelease(shadowColor);
        CGContextAddPath(ctx, squirclePath);
        CGContextSetRGBFillColor(ctx, 0.05, 0.24, 0.38, 1.0);
        CGContextFillPath(ctx);
        CGContextRestoreGState(ctx);
    }

    CGContextSaveGState(ctx);
    CGContextAddPath(ctx, squirclePath);
    CGContextClip(ctx);

    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGFloat comps[] = {
        0.035, 0.19, 0.35, 1.0,  // Deep ocean navy
        0.040, 0.44, 0.58, 1.0,  // Mid ocean blue
        0.080, 0.72, 0.68, 1.0,  // Bright tide teal
    };
    CGFloat locs[] = {0.0, 0.52, 1.0};
    CGGradientRef gradient = CGGradientCreateWithColorComponents(cs, comps, locs, 3);
    CGContextDrawLinearGradient(
        ctx, gradient,
        CGPointMake(CGRectGetMinX(bodyRect), CGRectGetMinY(bodyRect)),
        CGPointMake(CGRectGetMaxX(bodyRect), CGRectGetMaxY(bodyRect)),
        kCGGradientDrawsBeforeStartLocation | kCGGradientDrawsAfterEndLocation);
    CGGradientRelease(gradient);

    // Top-left soft glow highlight
    CGFloat glowComps[] = {
        1.0, 1.0, 1.0, 0.22,
        1.0, 1.0, 1.0, 0.0,
    };
    CGFloat glowLocs[] = {0.0, 1.0};
    CGGradientRef glow = CGGradientCreateWithColorComponents(cs, glowComps, glowLocs, 2);
    CGContextDrawRadialGradient(
        ctx, glow,
        CGPointMake(CGRectGetMinX(bodyRect) + bodyRect.size.width * 0.28,
                    CGRectGetMaxY(bodyRect) - bodyRect.size.height * 0.15),
        0.0,
        CGPointMake(CGRectGetMinX(bodyRect) + bodyRect.size.width * 0.28,
                    CGRectGetMaxY(bodyRect) - bodyRect.size.height * 0.15),
        bodyRect.size.width * 0.78,
        0);
    CGGradientRelease(glow);
    CGColorSpaceRelease(cs);

    // Subtle bottom tide wave silhouette
    CGMutablePathRef wave = CGPathCreateMutable();
    CGPathMoveToPoint(wave, NULL, CGRectGetMinX(bodyRect) - 2, CGRectGetMinY(bodyRect));
    CGPathAddLineToPoint(wave, NULL, CGRectGetMinX(bodyRect) - 2,
                         CGRectGetMinY(bodyRect) + bodyRect.size.height * 0.28);
    CGPathAddCurveToPoint(
        wave, NULL,
        CGRectGetMinX(bodyRect) + bodyRect.size.width * 0.30,
        CGRectGetMinY(bodyRect) + bodyRect.size.height * 0.40,
        CGRectGetMinX(bodyRect) + bodyRect.size.width * 0.68,
        CGRectGetMinY(bodyRect) + bodyRect.size.height * 0.10,
        CGRectGetMaxX(bodyRect) + 2,
        CGRectGetMinY(bodyRect) + bodyRect.size.height * 0.22);
    CGPathAddLineToPoint(wave, NULL, CGRectGetMaxX(bodyRect) + 2, CGRectGetMinY(bodyRect));
    CGPathCloseSubpath(wave);
    CGContextAddPath(ctx, wave);
    CGContextSetRGBFillColor(ctx, 1.0, 1.0, 1.0, 0.14);
    CGContextFillPath(ctx);
    CGPathRelease(wave);

    // RSS broadcast symbol anchored bottom-left inside the body
    CGPoint origin = CGPointMake(CGRectGetMinX(bodyRect) + bodyRect.size.width * 0.26,
                                 CGRectGetMinY(bodyRect) + bodyRect.size.height * 0.26);
    CGFloat strokeWidth = bodyRect.size.width * 0.115;
    CGFloat dotRadius = bodyRect.size.width * 0.095;

    CGContextSetLineCap(ctx, kCGLineCapRound);
    CGContextSetRGBStrokeColor(ctx, 1.0, 1.0, 1.0, 0.96);
    CGContextSetRGBFillColor(ctx, 1.0, 1.0, 1.0, 0.96);

    CGContextAddEllipseInRect(ctx, CGRectMake(origin.x - dotRadius, origin.y - dotRadius,
                                              dotRadius * 2.0, dotRadius * 2.0));
    CGContextFillPath(ctx);

    CGContextSetLineWidth(ctx, strokeWidth);
    CGContextAddArc(ctx, origin.x, origin.y, bodyRect.size.width * 0.28, 0.0, M_PI_2, 0);
    CGContextStrokePath(ctx);

    CGContextAddArc(ctx, origin.x, origin.y, bodyRect.size.width * 0.50, 0.0, M_PI_2, 0);
    CGContextStrokePath(ctx);

    // Crisp inner rim highlight
    CGContextAddPath(ctx, squirclePath);
    CGContextSetLineWidth(ctx, MAX(1.0, bodyRect.size.width * 0.012));
    CGContextSetRGBStrokeColor(ctx, 1.0, 1.0, 1.0, 0.22);
    CGContextStrokePath(ctx);

    CGContextRestoreGState(ctx);
    CGPathRelease(squirclePath);
    [NSGraphicsContext restoreGraphicsState];

    NSImage* img = [[NSImage alloc] initWithSize:NSMakeSize(size, size)];
    [img addRepresentation:rep];
    return img;
}

static BOOL writePNG(NSImage* image, NSString* path) {
    NSBitmapImageRep* rep = (NSBitmapImageRep*)image.representations.firstObject;
    if (!rep) {
        fprintf(stderr, "no bitmap rep for %s\n", path.UTF8String);
        return NO;
    }
    NSData* data = [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
    if (!data) {
        fprintf(stderr, "PNG encode returned nil for %s\n", path.UTF8String);
        return NO;
    }
    NSError* err = nil;
    if (![data writeToFile:path options:0 error:&err]) {
        fprintf(stderr, "writeToFile failed for %s: %s\n", path.UTF8String,
                err ? err.localizedDescription.UTF8String : "unknown");
        return NO;
    }
    return YES;
}

int main(int argc, const char* argv[]) {
    @autoreleasepool {
        if (argc < 2) {
            fprintf(stderr, "usage: make_icons <repo-root>\n");
            return 2;
        }
        NSString* root = [NSString stringWithUTF8String:argv[1]];
        NSFileManager* fm = [NSFileManager defaultManager];

        NSString* iconDir = [root stringByAppendingPathComponent:@"resources/icons"];
        NSString* iconsetDir = [iconDir stringByAppendingPathComponent:@"Tide.iconset"];
        NSString* extIconDir = [root stringByAppendingPathComponent:@"extensions/tide-chrome/icons"];

        [fm removeItemAtPath:iconsetDir error:nil];
        [fm createDirectoryAtPath:iconsetDir withIntermediateDirectories:YES attributes:nil error:nil];
        [fm createDirectoryAtPath:extIconDir withIntermediateDirectories:YES attributes:nil error:nil];

        struct Entry { const char* name; int px; };
        struct Entry entries[] = {
            {"icon_16x16.png", 16},
            {"icon_16x16@2x.png", 32},
            {"icon_32x32.png", 32},
            {"icon_32x32@2x.png", 64},
            {"icon_128x128.png", 128},
            {"icon_128x128@2x.png", 256},
            {"icon_256x256.png", 256},
            {"icon_256x256@2x.png", 512},
            {"icon_512x512.png", 512},
            {"icon_512x512@2x.png", 1024},
        };
        for (size_t i = 0; i < sizeof(entries) / sizeof(entries[0]); ++i) {
            NSString* name = [NSString stringWithUTF8String:entries[i].name];
            NSImage* img = renderIcon(entries[i].px, YES);
            if (!writePNG(img, [iconsetDir stringByAppendingPathComponent:name])) {
                fprintf(stderr, "failed to write %s\n", entries[i].name);
                return 1;
            }
        }

        int extSizes[] = {16, 32, 48, 128};
        for (size_t i = 0; i < sizeof(extSizes) / sizeof(extSizes[0]); ++i) {
            int px = extSizes[i];
            NSString* name = [NSString stringWithFormat:@"icon-%d.png", px];
            NSImage* img = renderIcon(px, NO);
            if (!writePNG(img, [extIconDir stringByAppendingPathComponent:name])) {
                fprintf(stderr, "failed to write %s\n", name.UTF8String);
                return 1;
            }
        }
        return 0;
    }
}
