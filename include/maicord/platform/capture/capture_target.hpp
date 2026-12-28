#pragma once

// Where a producer of pictures and the encoder meet (Android), and the captured-picture types the camera encoder
// uses. No picture passes through the client: a camera session (camera_capture.hpp) draws straight into the encoder's
// input window, which AMediaCodec reads (zero copies; the system scales and converts on the way). The owner of both
// keeps one target (zero-initialized) and hands it to each: the encoder publishes its window and extent
// (capture_target_set) as it makes or remakes its codec, and the producer attached at the time is pointed at it.
// Other systems keep the type (shared camera code names it) but have no producer that uses it.

#include "maicord/core/base.hpp"
#include "maicord/core/win32_kernel.hpp"
#include "maicord/gpu/gpu.hpp"
#if !defined(_WIN32) && !defined(__ANDROID__)
#include "maicord/gpu/video_planes.hpp"
#endif

struct ANativeWindow;

namespace maicord {

// One captured picture, valid during the sink's frame callback only. The consumer enqueues its GPU reads (the colour
// conversion) before it returns and keeps nothing: after the return the buffer goes back to the system, which may
// write the next picture into it.
struct CaptureFrame {
#if defined(_WIN32)
    GpuTexture* texture; // DXGI_FORMAT_B8G8R8A8_UNORM, shader-readable, subresource 0
#elif !defined(__ANDROID__)
    // One dma-buf plane of packed 32-bit pixels, with its modifier. The fd stays the producer's.
    GpuDmabufPlane plane;
#endif
    // Android: no picture, only the extent of the captured content, which the stream fits its encoded extent to.
    // The picture is the top-left width x height of the buffer.
    u32 width, height;
    // When the picture was composed: microseconds of the client clock.
    u64 timestamp_us;
    bool cursor; // the cursor is drawn into the pixels
};

enum class CaptureEnd : u8 {
    stopped,     // camera_stop
    closed,      // the camera was taken by another app
    denied,      // the permission was refused
    unsupported, // no camera is available
    failed,      // camera or encoder failure
};

// Points the producer at `window` (null: at nothing), at the extent it is to draw. Runs under the target's lock.
using CaptureRetarget = void (*)(void* producer, ANativeWindow* window, u32 width, u32 height) noexcept;

struct CaptureTarget {
    SRWLOCK lock;
    ANativeWindow* window; // the encoder's input window; null while it has none
    u32 width, height;     // the encoded extent
    void* producer;        // the attached producer, null for none
    CaptureRetarget retarget;
};

// Any thread (the encoder's). Returns once the producer no longer draws into the window published before.
inline void capture_target_set(CaptureTarget* target, ANativeWindow* window, u32 width, u32 height) noexcept {
    AcquireSRWLockExclusive(&target->lock);
    target->window = window;
    target->width = width;
    target->height = height;
    if (target->producer) target->retarget(target->producer, window, width, height);
    ReleaseSRWLockExclusive(&target->lock);
}

// The encoder's side when its window goes: the producer stops drawing into it, unless a newer encoder's window (made
// before this one went) replaced it.
inline void capture_target_withdraw(CaptureTarget* target, ANativeWindow* window) noexcept {
    AcquireSRWLockExclusive(&target->lock);
    if (window && target->window == window) {
        target->window = nullptr;
        target->width = target->height = 0;
        if (target->producer) target->retarget(target->producer, nullptr, 0, 0);
    }
    ReleaseSRWLockExclusive(&target->lock);
}

// The producer's side: from attach (pointed at the current window at once) until detach returns, `retarget` runs for
// each change, under the lock; the producer's own work that must not race a change (making its virtual display or
// camera session) takes the same lock.
inline void capture_target_attach(CaptureTarget* target, void* producer, CaptureRetarget retarget) noexcept {
    AcquireSRWLockExclusive(&target->lock);
    target->producer = producer;
    target->retarget = retarget;
    retarget(producer, target->window, target->width, target->height);
    ReleaseSRWLockExclusive(&target->lock);
}
inline void capture_target_detach(CaptureTarget* target) noexcept {
    AcquireSRWLockExclusive(&target->lock);
    target->producer = nullptr;
    ReleaseSRWLockExclusive(&target->lock);
}

} // namespace maicord
