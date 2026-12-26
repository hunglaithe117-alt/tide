// Sanitizer builds run several times slower and keep freed memory around, so tests that bound
// time or memory have to know.
#pragma once

#ifndef __has_feature
#define __has_feature(x) 0
#endif

namespace tide::test {

#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
constexpr bool kSanitized = true;
#else
constexpr bool kSanitized = false;
#endif

constexpr int kTimeScale = kSanitized ? 5 : 1;

}  // namespace tide::test
