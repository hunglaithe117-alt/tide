// Helpers shared by the bridge tests.
#pragma once

#import <Foundation/Foundation.h>

#include <QCoreApplication>
#include <QString>

#include <functional>
#include <memory>
#include <sstream>

#include <spdlog/sinks/ostream_sink.h>
#include <spdlog/spdlog.h>

// Runs both loops: a QCoreApplication does not drive the CFRunLoop that system callbacks need.
inline bool pumpUntil(const std::function<bool()>& done, double seconds = 5.0) {
    NSDate* deadline = [NSDate dateWithTimeIntervalSinceNow:seconds];
    while (!done()) {
        if (deadline.timeIntervalSinceNow < 0) return false;
        @autoreleasepool {
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.005, true);
        }
        QCoreApplication::processEvents();
    }
    return true;
}

inline void pumpFor(double seconds) {
    pumpUntil([] { return false; }, seconds);
}

// Records what is written to spdlog's default logger, which is where the bridges log.
class CapturedDefaultLogger {
public:
    CapturedDefaultLogger()
        : previous_(spdlog::default_logger()),
          logger_(std::make_shared<spdlog::logger>(
              "capture", std::make_shared<spdlog::sinks::ostream_sink_mt>(stream_, true))) {
        logger_->set_pattern("%v");
        logger_->set_level(spdlog::level::trace);
        spdlog::set_default_logger(logger_);
    }

    ~CapturedDefaultLogger() { spdlog::set_default_logger(previous_); }

    CapturedDefaultLogger(const CapturedDefaultLogger&) = delete;
    CapturedDefaultLogger& operator=(const CapturedDefaultLogger&) = delete;

    QString text() const { return QString::fromStdString(stream_.str()); }

private:
    std::ostringstream stream_;
    std::shared_ptr<spdlog::logger> previous_;
    std::shared_ptr<spdlog::logger> logger_;
};
