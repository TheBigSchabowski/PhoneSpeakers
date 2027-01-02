#pragma once

#include <CoreAudio/CoreAudio.h>

#include <algorithm>
#include <string>
#include <vector>

// Short ways to ask CoreAudio for the properties of a device.

template <typename T>
T get(AudioObjectID object, AudioObjectPropertySelector selector,
      AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal) {
    T value{};
    UInt32 size = sizeof value;
    const AudioObjectPropertyAddress a{selector, scope, 0};
    AudioObjectGetPropertyData(object, &a, 0, nullptr, &size, &value);
    return value;
}

inline std::vector<AudioObjectID> list(AudioObjectID object, AudioObjectPropertySelector selector,
                                AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal) {
    const AudioObjectPropertyAddress a{selector, scope, 0};
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(object, &a, 0, nullptr, &size) != noErr) {
        return {};
    }
    std::vector<AudioObjectID> ids(size / sizeof(AudioObjectID));
    AudioObjectGetPropertyData(object, &a, 0, nullptr, &size, ids.data());
    return ids;
}

inline std::string name(AudioObjectID device) {
    char text[256] = "";
    if (auto string = get<CFStringRef>(device, kAudioObjectPropertyName)) {
        CFStringGetCString(string, text, sizeof text, kCFStringEncodingUTF8);
        CFRelease(string);
    }
    return text;
}

inline void setBuffer(AudioObjectID device, UInt32 frames) {
    const auto range = get<AudioValueRange>(device, kAudioDevicePropertyBufferFrameSizeRange);
    if (range.mMaximum > 0) {
        frames = static_cast<UInt32>(std::clamp<double>(frames, range.mMinimum, range.mMaximum));
    }
    const AudioObjectPropertyAddress a{kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal, 0};
    AudioObjectSetPropertyData(device, &a, 0, nullptr, sizeof frames, &frames);
}
