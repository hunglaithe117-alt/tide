# 06 — macOS Platform Bridges Specification

**Parent baseline:** [docs/architecture.md](../architecture.md) · **Status:** Detailed Design (v1.0)

All macOS-specific frameworks are isolated behind pure C++ abstract interfaces in `src/platform/interfaces/` (`tide_platform_iface`), implemented in Objective-C++ (`.mm`, ARC enabled) under `src/platform/mac/` (`tide_platform_mac`). Headless unit/UI tests inject mock implementations without linking AppKit or UserNotifications.

---

## 1. `INotificationBridge` (`notification_bridge.mm`)

Wraps **`UNUserNotificationCenter`** (`UserNotifications.framework`).

### 1.1 Interface
```cpp
struct PlatformNotification {
    QString identifier;   // e.g., "feed-42-<epoch>" or "article-108"
    QString title;        // e.g., "The Verge"
    QString subtitle;     // optional
    QString body;         // e.g., "3 new articles" or article title
    QString deepLinkUrl;  // "tide://article/108" or "tide://feed/42"
};

class INotificationBridge : public QObject {
    Q_OBJECT
public:
    virtual void requestAuthorization() = 0;
    virtual void deliver(const PlatformNotification& n) = 0;
    virtual void removeDeliveredForFeed(qint64 feedId) = 0;
signals:
    void authorizationChanged(bool granted);
    void notificationActivated(QString deepLinkUrl);
};
```

### 1.2 Behavior & Coalescing (`NotificationService`)
- `UNUserNotificationCenterDelegate` is installed at app startup (`AppController`) to handle foreground banner presentation (`willPresentNotification`) and click callbacks (`didReceiveNotificationResponse`), marshaling `notificationActivated(deepLinkUrl)` back onto the Qt main thread.
- **Dev-build guard:** `UNUserNotificationCenter.currentNotificationCenter` throws an Objective-C exception if invoked from an unbundled bare binary (no `CFBundleIdentifier`). The bridge checks `NSBundle.mainBundle.bundleIdentifier != nil` and degrades gracefully to a no-op with a warning log in CLI/test runs.
- **`NotificationService` policy:**
  - Never notifies for `is_hidden == 1` or already-read articles (e.g., marked read by a rule).
  - Respects `notifications.enabled`, per-feed `feed.notify_new`, and `quiet_hours` (`quiet_start`–`quiet_end`, handling wrap-around past midnight like `22:00` → `08:00`).
  - Throttles to **at most 1 notification per feed per 15 minutes**, coalescing multiple new items into `"<N> new articles"` with `deepLinkUrl = "tide://feed/<id>"` (or single article title + `"tide://article/<id>"` when `N == 1`).
  - Rules with explicit `notify` action can bypass feed-level mute (still respecting global quiet hours unless marked urgent).

---

## 2. `IPowerAndActivityBridge` (`power_bridge.mm`)

Drives `FetchScheduler` sleep/idle pausing and wake catch-up ([03-network-and-scheduler-spec.md](03-network-and-scheduler-spec.md)).

```cpp
class IPowerAndActivityBridge : public QObject {
    Q_OBJECT
public:
    virtual bool isSystemSleeping() const = 0;
    virtual bool isScreenLocked() const = 0;
    virtual qint64 userIdleSeconds() const = 0;
signals:
    void willSleep();
    void didWake();
    void screenLockChanged(bool locked);
};
```

**macOS implementation:**
- Sleep/Wake: `NSWorkspace.sharedWorkspace.notificationCenter` observing `NSWorkspaceWillSleepNotification` and `NSWorkspaceDidWakeNotification`.
- Screen Lock/Unlock: `NSDistributedNotificationCenter.defaultCenter` observing `com.apple.screenIsLocked` and `com.apple.screenIsUnlocked`.
- User Idle Time: `CGEventSourceSecondsSinceLastEventType(kCGEventSourceStateCombinedSessionState, kCGAnyInputEventType)` (`CoreGraphics.framework`).
- App Nap: Do NOT globally disable App Nap (battery-friendly); rely on normal macOS timer coalescing during idle and wake catch-up on `didWake()`.

---

## 3. `IKeychainBridge` (`keychain_bridge.mm`)

Wraps **macOS Keychain** (`Security.framework`: `SecItemAdd`, `SecItemCopyMatching`, `SecItemUpdate`, `SecItemDelete`).

```cpp
class IKeychainBridge {
public:
    virtual ~IKeychainBridge() = default;
    virtual bool setSecret(const QString& key, const QString& secret, QString* error) = 0;
    virtual std::optional<QString> getSecret(const QString& key, QString* error) const = 0;
    virtual bool deleteSecret(const QString& key, QString* error) = 0;
};
```

- **Service identifier:** `kSecAttrService = "app.tide.reader"`, `kSecClass = kSecClassGenericPassword`, `kSecAttrAccessible = kSecAttrAccessibleAfterFirstUnlock`.
- **Key namespaces:**
  - `webhook.<id>` (webhook / Slack / Discord / Teams target URL & optional HMAC secret)
  - `imap.<feed_id>` (IMAP password or OAuth refresh token)
  - `ai.api_key` (OpenAI-compatible endpoint API key)
  - `sync.token` (FreshRSS / Google Reader API password or auth token)
- **Invariant:** Secrets are NEVER written to SQLite, `QSettings`, or `spdlog` files.

---

## 4. `ILoginItemBridge` (`login_item_bridge.mm`)

Wraps **`SMAppService.mainAppService`** (`ServiceManagement.framework`, macOS 13+).

```cpp
class ILoginItemBridge {
public:
    virtual ~ILoginItemBridge() = default;
    virtual bool isLaunchAtLoginEnabled() const = 0;
    virtual bool setLaunchAtLoginEnabled(bool enabled, QString* error) = 0;
};
```

- Calls `registerAndReturnError:` / `unregisterAndReturnError:`; surfaces macOS System Settings approval state (`SMAppServiceStatusRequiresApproval`) cleanly in `Preferences → General`.

---

## 5. `IDockBadgeBridge` (`dock_badge_bridge.mm`)

Wraps **`NSApplication.sharedApplication.dockTile`**.

```cpp
class IDockBadgeBridge {
public:
    virtual ~IDockBadgeBridge() = default;
    virtual void setUnreadCount(int count) = 0; // 0 clears badge; >9999 displays "9999+"
};
```

- Always invoked on the main thread; clears badge immediately when `notifications.dock_badge == false`.

---

## 6. `ISpeechBridge` (`speech_bridge.mm`)

Wraps **`AVSpeechSynthesizer`** (`AVFoundation.framework`) for unlimited native Listen (TTS) without requiring `QtTextToSpeech` (missing in Conan qtbase).

```cpp
struct SpeechVoice {
    QString identifier;
    QString name;
    QString language; // BCP-47, e.g. "en-US"
};

enum class SpeechState { Stopped, Speaking, Paused };

class ISpeechBridge : public QObject {
    Q_OBJECT
public:
    virtual QVector<SpeechVoice> availableVoices() const = 0;
    virtual void speak(const QString& plainText, const QString& voiceId, float rate) = 0;
    virtual void pause() = 0;
    virtual void resume() = 0;
    virtual void stop() = 0;
    virtual SpeechState state() const = 0;
signals:
    void stateChanged(SpeechState state);
    void progressChanged(int charOffset, int charLength);
    void finished();
};
```

- **Rate mapping:** UI multiplier `0.75×..2.5×` mapped safely into `[AVSpeechUtteranceMinimumSpeechRate, AVSpeechUtteranceMaximumSpeechRate]` around `AVSpeechUtteranceDefaultSpeechRate`.
- **Long articles:** Split plain text by paragraph boundaries (~2,000 chars per `AVSpeechUtterance`) queued sequentially so `stop()`/`pause()` remain instantaneous and memory usage stays low.

---

## 7. Deep Link & File-Open Routing (`QFileOpenEvent`)

- Qt's `QApplication` receives macOS `kAEGetURL` Apple Events as `QFileOpenEvent` (`event->url()`), and Finder `.opml` opens arrive as `QFileOpenEvent` with `event->file()`. Both are handled in C++ directly, so there is **no** `IUrlSchemeBridge` and no `.mm` file for this route.
- Supported deep links:
  - `tide://article/<id>` → focus MainWindow, select article, open in `ReaderView`
  - `tide://feed/<id>` → focus MainWindow, select feed in Sidebar
  - `tide://subscribe?url=<encoded_http_url>` → open `AddFeedDialog` pre-populated (user MUST confirm before subscribing—prevents silent drive-by subscription from untrusted links!)
- `.opml` opens run the same import path as `File → Import OPML`; when a second instance received the event, it forwards the path to the primary instance over the single-instance socket (`01 §7`) and exits `0`.

---

## 8. Acceptance Criteria

- [ ] Every platform bridge compiles cleanly under `OBJCXX` with `-fobjc-arc` and zero leaks.
- [ ] All services (`NotificationService`, `FetchScheduler`, `OutboxWorker`, `AiService`, `ReaderView`) compile and pass unit tests with mock platform interfaces on headless runners.
- [ ] Unbundled test execution never crashes `UNUserNotificationCenter`.
- [ ] Keychain round-trip (`setSecret` → `getSecret` → `deleteSecret`) passes manual macOS integration check without prompting repeatedly after unlock.
- [ ] `AVSpeechSynthesizer` speaks, pauses, resumes, changes rate, and stops cleanly on multi-paragraph articles.
