// A call's outputs and the one chosen, through Java's InCall: see call_route.h.

#include "android/call_route.h"

#include <string_view>
#include <utility>

#include "android/java.h"
#include "ratcast/log.h"

namespace ratcast::android {
namespace {

/// InCall.kind()'s words.
AudioDeviceKind kind_of(std::string_view kind) {
    if (kind == "speaker") return AudioDeviceKind::Loudspeaker;
    if (kind == "earpiece") return AudioDeviceKind::Earpiece;
    if (kind == "wired") return AudioDeviceKind::Wired;
    if (kind == "usb") return AudioDeviceKind::Usb;
    if (kind == "bluetooth") return AudioDeviceKind::Bluetooth;
    return AudioDeviceKind::Unknown;
}

std::string string_at(JNIEnv* env, jobjectArray strings, jsize at) {
    auto* text = static_cast<jstring>(env->GetObjectArrayElement(strings, at));
    if (!text) return {};
    std::string read;
    if (const char* chars = env->GetStringUTFChars(text, nullptr)) {
        read = chars;
        env->ReleaseStringUTFChars(text, chars);
    }
    env->DeleteLocalRef(text);
    return read;
}

}  // namespace

Result<std::vector<AudioDeviceInfo>> call_outputs() {
    JNIEnv* env = jni_env();
    if (!env || !jni_context()) return fail(Errc::Unavailable);
    jclass type = jni_class(env, "ratcast.engine.InCall");
    if (!type) return fail(Errc::Unavailable);
    auto* listed = static_cast<jobjectArray>(env->CallStaticObjectMethod(
        type,
        env->GetStaticMethodID(type, "outputs", "(Landroid/content/Context;)[Ljava/lang/String;"),
        jni_context()));
    env->DeleteLocalRef(type);
    if (jni_failed(env) || !listed) {
        LOG_WARN("engine", "the system lists no outputs for a call");
        return fail(Errc::Unavailable);
    }
    std::vector<AudioDeviceInfo> outputs;
    const jsize strings = env->GetArrayLength(listed);
    for (jsize at = 0; at + 2 < strings; at += 3) {
        outputs.push_back({.id = string_at(env, listed, at),
                           .name = string_at(env, listed, at + 2),
                           .kind = kind_of(string_at(env, listed, at + 1))});
    }
    env->DeleteLocalRef(listed);
    return outputs;
}

void route_call(const std::string& id) {
    JNIEnv* env = jni_env();
    if (!env || !jni_context()) return;  // enter_call() has said so
    jclass type = jni_class(env, "ratcast.engine.InCall");
    if (!type) return;
    jstring chosen = env->NewStringUTF(id.c_str());
    env->CallStaticVoidMethod(type, env->GetStaticMethodID(type, "choose", "(Ljava/lang/String;)V"),
                              chosen);
    if (jni_failed(env)) LOG_WARN("engine", "the call is not routed to " << id);
    env->DeleteLocalRef(chosen);
    env->DeleteLocalRef(type);
}

}  // namespace ratcast::android
