// Opt-in checks with visible or audible effects, run by hand. Never registered with ctest.
//   cmake --build <dir> --target tide_platform_mac_manual
//   <dir>/tests/tide_platform_mac_manual.app/Contents/MacOS/tide_platform_mac_manual <check>
// It is a bundle with its own identifier, so it never touches Tide's own permissions.
#import <Foundation/Foundation.h>

#include <QGuiApplication>
#include <QTextStream>
#include <QTimer>

#include <functional>
#include <map>

#include "platform/mac/mac_bridges.h"

using namespace tide::platform;

namespace {

constexpr const char* kUsage =
    "status        print idle time, lock state and login item status; changes nothing\n"
    "power         print sleep, wake and lock events until Ctrl-C\n"
    "notify        ask for permission, post one notification, wait for a click\n"
    "badge         show 7, then 9999+, then clear the Dock badge\n"
    "speak         speak aloud: pause at 3 s, resume, restart faster, stop, then finish\n"
    "login-on      register this checker as a login item\n"
    "login-off     unregister it again\n";

void say(const QString& line) {
    QTextStream(stdout) << line << Qt::endl;
}

void after(int ms, const std::function<void()>& action) {
    QTimer::singleShot(ms, qApp, action);
}

QString loginStatus(const ILoginItemBridge& bridge) {
    switch (bridge.status()) {
        case LoginItemStatus::Disabled:
            return QStringLiteral("disabled");
        case LoginItemStatus::Enabled:
            return QStringLiteral("enabled");
        case LoginItemStatus::RequiresApproval:
            return QStringLiteral("requires approval");
        case LoginItemStatus::Unavailable:
            return QStringLiteral("unavailable");
    }
    return {};
}

void setLogin(ILoginItemBridge& bridge, bool enabled) {
    QString error;
    const bool ok = bridge.setLaunchAtLoginEnabled(enabled, &error);
    say(QStringLiteral("ok=%1 status=%2 %3").arg(ok).arg(loginStatus(bridge), error));
    after(0, [] { qApp->quit(); });
}

void speak(ISpeechBridge& speech) {
    const QString text =
        QStringLiteral("This is the first paragraph, spoken at the normal speed. ").repeated(6) +
        QStringLiteral("\n\nAnd this is the second paragraph.");
    speech.speak(text, {}, 1.0F);
    after(3000, [&] { speech.pause(); });
    after(5000, [&] { speech.resume(); });
    after(8000, [&] { speech.pause(); });
    // Replaces speech that is paused.
    after(9000, [&, text] { speech.speak(text, {}, 2.0F); });
    after(13000, [&] { speech.stop(); });
    after(14000, [&] {
        QObject::connect(&speech, &ISpeechBridge::finished, qApp, &QCoreApplication::quit);
        speech.speak(QStringLiteral("Finished."), {}, 1.0F);
    });
}

}  // namespace

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    const QString check = app.arguments().value(1);

    const auto notifications = mac::makeNotificationBridge();
    const auto power = mac::makePowerAndActivityBridge();
    const auto login = mac::makeLoginItemBridge();
    const auto badge = mac::makeDockBadgeBridge();
    const auto speech = mac::makeSpeechBridge();

    QObject::connect(power.get(), &IPowerAndActivityBridge::willSleep, [] { say("will sleep"); });
    QObject::connect(power.get(), &IPowerAndActivityBridge::didWake, [] { say("did wake"); });
    QObject::connect(power.get(), &IPowerAndActivityBridge::screenLockChanged,
                     [](bool locked) { say(locked ? "locked" : "unlocked"); });
    QObject::connect(speech.get(), &ISpeechBridge::stateChanged, [](SpeechState state) {
        say(QStringLiteral("speech state %1").arg(static_cast<int>(state)));
    });
    QObject::connect(speech.get(), &ISpeechBridge::progressChanged, [](int offset, int length) {
        say(QStringLiteral("speaking %1+%2").arg(offset).arg(length));
    });

    const std::map<QString, std::function<void()>> checks{
        {"status",
         [&] {
             say(QStringLiteral("idle=%1 locked=%2 login=%3 voices=%4")
                     .arg(power->userIdleSeconds())
                     .arg(power->isScreenLocked())
                     .arg(loginStatus(*login))
                     .arg(speech->availableVoices().size()));
             after(0, [] { qApp->quit(); });
         }},
        {"power", [] { say("waiting for sleep, wake and lock events"); }},
        {"notify",
         [&] {
             QObject::connect(notifications.get(), &INotificationBridge::notificationActivated,
                              [](const QString& url) {
                                  say("activated " + url);
                                  qApp->quit();
                              });
             QObject::connect(
                 notifications.get(), &INotificationBridge::authorizationChanged,
                 [&](bool granted) {
                     say(granted ? "authorized" : "denied");
                     if (!granted) return qApp->quit();
                     notifications->deliver(
                         {"feed-42-1", "Tide check", {}, "Click me", "tide://feed/42", 42});
                 });
             notifications->requestAuthorization();
         }},
        {"badge",
         [&] {
             badge->setUnreadCount(7);
             after(3000, [&] { badge->setUnreadCount(10000); });
             after(6000, [&] { badge->setUnreadCount(0); });
             after(8000, [] { qApp->quit(); });
         }},
        {"speak", [&] { speak(*speech); }},
        {"login-on", [&] { setLogin(*login, true); }},
        {"login-off", [&] { setLogin(*login, false); }},
    };

    const auto selected = checks.find(check);
    if (selected == checks.end()) {
        QTextStream(stderr) << kUsage;
        return 2;
    }
    selected->second();
    return QGuiApplication::exec();
}
