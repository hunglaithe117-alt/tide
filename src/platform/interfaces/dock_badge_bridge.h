// 06 §5 — Dock tile badge. Always invoked on the main thread.
#pragma once

namespace tide::platform {

class IDockBadgeBridge {
public:
    virtual ~IDockBadgeBridge() = default;

    virtual void setUnreadCount(int count) = 0;  // 0 clears; >9999 displays "9999+"
};

}  // namespace tide::platform
