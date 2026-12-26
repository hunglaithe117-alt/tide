#import <AppKit/AppKit.h>

#include "platform/mac/mac_bridges_internal.h"

#include <memory>

namespace tide::platform::mac {
namespace {

constexpr int kMaxShownCount = 9999;

class MacDockBadgeBridge final : public IDockBadgeBridge {
public:
    void setUnreadCount(int count) override {
        NSString* label = count > 0 ? dockBadgeLabel(count).toNSString() : nil;
        if (NSThread.isMainThread) {
            apply(label);
            return;
        }
        dispatch_async(dispatch_get_main_queue(), ^{
          apply(label);
        });
    }

private:
    static void apply(NSString* label) {
        // NSApp, not sharedApplication: the latter would create a plain NSApplication, which breaks
        // Qt when it runs before QApplication. Without an application there is no Dock tile.
        NSApp.dockTile.badgeLabel = label;
    }
};

}  // namespace

QString dockBadgeLabel(int count) {
    if (count <= 0) return {};
    if (count > kMaxShownCount) return QStringLiteral("%1+").arg(kMaxShownCount);
    return QString::number(count);
}

std::unique_ptr<IDockBadgeBridge> makeDockBadgeBridge() {
    return std::make_unique<MacDockBadgeBridge>();
}

}  // namespace tide::platform::mac
