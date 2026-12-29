#include "maicord/core/win32_process.hpp"
#include "maicord/core/memory.hpp"
#include "maicord/core/time.hpp"
#include "maicord/os/thread.hpp"
#include "maicord/os/wait.hpp"
#include "maicord/platform/net/worker.hpp"
#include "worker_startup.hpp"

namespace maicord {
namespace {

inline constexpr u32 kStopSignalValue = 0x53544F50u;

NetworkWorkerResult success() noexcept { return NetworkWorkerResult{0, NetworkWorkerError::none}; }

NetworkWorkerResult failure(NetworkWorkerError error, u32 native_error) noexcept {
    return NetworkWorkerResult{native_error, error};
}

// The worker keeps its thread and ready event in HANDLE-typed members: the Thread* and Waitable of the os layer.
Thread* thread_of(const NetworkWorker* worker) noexcept { return static_cast<Thread*>(worker->thread); }

void close_worker(NetworkWorker* worker) noexcept {
    thread_close(thread_of(worker));
    waitable_close(worker->ready_event);
    reset_value<NetworkWorker>(worker);
}

NetworkWorkerStep dispatch(NetworkWorker* worker, NetworkWorkerEventKind kind,
                           const NetworkPollResult& poll) noexcept {
    const NetworkWorkerEvent event{poll, clock_monotonic_milliseconds(), kind};
    return worker->handler(worker->context, &worker->loop, event);
}

#if defined(_WIN32)

// One process-wide network thread and one IOCP for every NetworkWorker: Gateway, REST, CDN, uploads and files all
// submit through the same completion port. Each worker keeps its own loop alias (same port, canonical pointer) and
// its own deadline; every operation carries a generation-tagged route token into a fixed slot table, so completing
// one never dereferences the worker's loop memory. A worker exit clears its slot before done_event releases the
// memory, and a stale completion from an exited worker or a reused slot is dropped. A handler still only ever runs
// on this one thread, so per-worker ordering and non-reentrancy are unchanged.
inline constexpr u32 kSharedRouteCount = 128;
inline constexpr u32 kSharedRouteBits = 7;
inline constexpr u32 kSharedRouteMask = kSharedRouteCount - 1;
struct SharedRoute {
    NetworkWorker* worker;
    u32 generation;
};
SharedRoute g_routes[kSharedRouteCount];
u32 g_route_generation = 1;
SRWLOCK g_lock{};
NetworkLoop g_loop{};
NetworkSignal g_control{};
NetworkWorker* g_workers = nullptr;
Thread* g_thread = nullptr;
bool g_loop_ready = false;

void release_route_locked(NetworkWorker* worker) noexcept {
    const u32 token = worker->loop.route;
    if (!token) return;
    const u32 slot = token & kSharedRouteMask;
    if (slot < kSharedRouteCount && g_routes[slot].worker == worker &&
        g_routes[slot].generation == (token >> kSharedRouteBits)) {
        g_routes[slot].worker = nullptr;
    }
}

void unlink_worker_locked(NetworkWorker* worker) noexcept {
    NetworkWorker** link = &g_workers;
    while (*link && *link != worker) link = &(*link)->shared_next;
    if (*link) *link = worker->shared_next;
    worker->shared_next = nullptr;
    worker->shared_registered = false;
    worker->shared_exited = true;
    worker->shared_deadline_ms = 0;
    release_route_locked(worker);
}

void apply_step(NetworkWorker* worker, NetworkWorkerStep step) noexcept {
    bool exited = false;
    const u64 now = clock_monotonic_milliseconds();
    AcquireSRWLockExclusive(&g_lock);
    if (worker->shared_registered && !worker->shared_exited) {
        if (step.exit) {
            unlink_worker_locked(worker);
            exited = true;
        } else if (step.wait_milliseconds == INFINITE) {
            worker->shared_deadline_ms = 0;
        } else if (step.wait_milliseconds == 0) {
            worker->shared_deadline_ms = now ? now : 1;
        } else {
            const u64 due = now + step.wait_milliseconds;
            worker->shared_deadline_ms = due < now ? ~u64{0} : due;
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
    if (exited) event_set(worker->done_event);
}

bool worker_registered(NetworkWorker* worker) noexcept {
    if (!worker) return false;
    AcquireSRWLockShared(&g_lock);
    const bool active = worker->shared_registered && !worker->shared_exited;
    ReleaseSRWLockShared(&g_lock);
    return active;
}

void run_pending_starts() noexcept {
    for (;;) {
        NetworkWorker* worker = nullptr;
        AcquireSRWLockExclusive(&g_lock);
        for (NetworkWorker* it = g_workers; it; it = it->shared_next) {
            if (!it->shared_pending_start) continue;
            it->shared_pending_start = false;
            it->started = true;
            worker = it;
            break;
        }
        ReleaseSRWLockExclusive(&g_lock);
        if (!worker) return;
        // Asynchronous start signals ready first so its owner may post at once; synchronous start waits for the
        // started callback to finish before signalling, as the per-thread worker did.
        if (worker->asynchronous_start) event_set(worker->ready_event);
        const NetworkPollResult empty{};
        const NetworkWorkerStep step = dispatch(worker, NetworkWorkerEventKind::started, empty);
        if (!worker->asynchronous_start) event_set(worker->ready_event);
        apply_step(worker, step);
    }
}

NetworkWorker* route_worker(u32 token) noexcept {
    if (!token) return nullptr;
    const u32 slot = token & kSharedRouteMask;
    const u32 generation = token >> kSharedRouteBits;
    if (slot >= kSharedRouteCount || !generation) return nullptr;
    AcquireSRWLockShared(&g_lock);
    NetworkWorker* const worker =
        g_routes[slot].generation == generation ? g_routes[slot].worker : nullptr;
    ReleaseSRWLockShared(&g_lock);
    return worker;
}

void dispatch_completion(const NetworkPollResult& polled) noexcept {
    NetworkWorker* const worker = route_worker(polled.completion.route);
    if (!worker) return;
    const NetworkWorkerEventKind kind =
        polled.completion.kind == NetworkOperationKind::signal && polled.completion.signal == &worker->stop_signal &&
                polled.completion.signal_value == kStopSignalValue
            ? NetworkWorkerEventKind::stop_requested
            : NetworkWorkerEventKind::completion;
    const NetworkWorkerStep step = dispatch(worker, kind, polled);
    apply_step(worker, step);
}

void dispatch_deadlines() noexcept {
    NetworkWorker* due[64];
    u32 count = 0;
    const u64 now = clock_monotonic_milliseconds();
    AcquireSRWLockExclusive(&g_lock);
    for (NetworkWorker* it = g_workers; it && count < 64; it = it->shared_next) {
        if (!it->shared_deadline_ms || it->shared_deadline_ms > now) continue;
        it->shared_deadline_ms = 0;
        due[count++] = it;
    }
    ReleaseSRWLockExclusive(&g_lock);
    for (u32 i = 0; i < count; ++i) {
        if (!worker_registered(due[i])) continue;
        NetworkPollResult timeout{};
        timeout.state = NetworkPollState::timeout;
        const NetworkWorkerStep step = dispatch(due[i], NetworkWorkerEventKind::deadline, timeout);
        apply_step(due[i], step);
    }
}

void dispatch_poll_error(const NetworkPollResult& polled) noexcept {
    NetworkWorker* active[64];
    u32 count = 0;
    AcquireSRWLockShared(&g_lock);
    for (NetworkWorker* it = g_workers; it && count < 64; it = it->shared_next) active[count++] = it;
    ReleaseSRWLockShared(&g_lock);
    for (u32 i = 0; i < count; ++i) {
        if (!worker_registered(active[i])) continue;
        const NetworkWorkerStep step = dispatch(active[i], NetworkWorkerEventKind::poll_error, polled);
        apply_step(active[i], step);
    }
}

u32 network_dispatcher_main(void*) noexcept {
    for (;;) {
        run_pending_starts();
        u64 now = clock_monotonic_milliseconds();
        u32 wait = INFINITE;
        AcquireSRWLockShared(&g_lock);
        for (NetworkWorker* it = g_workers; it; it = it->shared_next) {
            const u64 deadline = it->shared_deadline_ms;
            if (!deadline) continue;
            if (deadline <= now) {
                wait = 0;
                break;
            }
            const u64 remaining = deadline - now;
            if (remaining < wait) wait = static_cast<u32>(remaining);
        }
        ReleaseSRWLockShared(&g_lock);

        NetworkPollResult polled = network_loop_poll(&g_loop, wait);
        run_pending_starts();
        if (polled.state == NetworkPollState::timeout) {
            dispatch_deadlines();
        } else if (polled.state == NetworkPollState::error) {
            dispatch_poll_error(polled);
        } else {
            dispatch_completion(polled);
        }
    }
}

NetworkWorkerResult ensure_dispatcher_locked() noexcept {
    if (g_loop_ready) return success();
    const NetworkResult initialized = network_loop_initialize(&g_loop);
    if (!initialized.ok()) return failure(NetworkWorkerError::network_initialize, initialized.native_error);
    g_loop.canonical = nullptr;
    g_loop.route = 0;
    reset_value(&g_control);
    g_loop_ready = true;
    u32 thread_error = 0;
    g_thread = thread_start(network_dispatcher_main, nullptr, 256 * 1024, &thread_error);
    if (!g_thread) {
        g_loop_ready = false;
        network_loop_release(&g_loop);
        return failure(NetworkWorkerError::thread_create, thread_error);
    }
    return success();
}

NetworkWorkerResult launch_worker(NetworkWorker* worker, NetworkWorkerHandler handler, void* context,
                                  bool asynchronous) noexcept {
    reset_value<NetworkWorker>(worker);
    worker->handler = handler;
    worker->context = context;
    worker->asynchronous_start = asynchronous;
    worker->ready_event = event_create(true, false);
    if (!worker->ready_event) return failure(NetworkWorkerError::event_create, thread_last_error());
    worker->done_event = event_create(true, false);
    if (!worker->done_event) {
        const u32 native_error = thread_last_error();
        waitable_close(worker->ready_event);
        reset_value<NetworkWorker>(worker);
        return failure(NetworkWorkerError::event_create, native_error);
    }
    NetworkWorkerResult ready;
    AcquireSRWLockExclusive(&g_lock);
    ready = ensure_dispatcher_locked();
    if (ready.ok()) {
        worker->thread = reinterpret_cast<HANDLE>(g_thread);
        reset_value(&worker->loop);
        worker->loop.completion_port = g_loop.completion_port;
        worker->loop.canonical = &g_loop;
        u32 slot = kSharedRouteCount;
        for (u32 index = 0; index < kSharedRouteCount; ++index) {
            if (!g_routes[index].worker) {
                slot = index;
                break;
            }
        }
        if (slot == kSharedRouteCount) {
            ready = failure(NetworkWorkerError::thread_create, 4u /* ERROR_TOO_MANY_OPEN_FILES */);
        } else {
            if (++g_route_generation == 0) g_route_generation = 1;
            g_routes[slot] = {worker, g_route_generation};
            worker->loop.route = (g_route_generation << kSharedRouteBits) | slot;
            worker->shared_pending_start = true;
            worker->shared_registered = true;
            worker->shared_exited = false;
            worker->shared_deadline_ms = 0;
            worker->shared_next = g_workers;
            g_workers = worker;
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
    if (!ready.ok()) {
        waitable_close(worker->done_event);
        waitable_close(worker->ready_event);
        reset_value<NetworkWorker>(worker);
        return ready;
    }
    // The control signal's pending flag coalesces registrations: an already pending wake scans the whole list.
    static_cast<void>(network_signal_post(&g_loop, &g_control, 1));
    return success();
}

#else

u32 network_worker_main(void* parameter) noexcept {
    auto* worker = static_cast<NetworkWorker*>(parameter);
    const NetworkResult initialized = network_loop_initialize(&worker->loop);
    if (!initialized.ok()) {
        network_worker_detail::publish_startup_failure(worker, initialized);
        return 1;
    }

    // A synchronous start signals ready after the started step, so it returns with the step done. An asynchronous
    // start signals first: its owner may post to the loop at once, and the step sees a flag the owner raised before it
    // found the event unset (the set and the owner's check are full barriers).
    worker->started = true;
    if (worker->asynchronous_start) event_set(worker->ready_event);
    NetworkPollResult empty{};
    NetworkWorkerStep step = dispatch(worker, NetworkWorkerEventKind::started, empty);
    if (!worker->asynchronous_start) event_set(worker->ready_event);

    while (!step.exit) {
        const NetworkPollResult polled = network_loop_poll(&worker->loop, step.wait_milliseconds);
        if (polled.state == NetworkPollState::timeout) {
            step = dispatch(worker, NetworkWorkerEventKind::deadline, polled);
        } else if (polled.state == NetworkPollState::error) {
            step = dispatch(worker, NetworkWorkerEventKind::poll_error, polled);
        } else if (polled.completion.kind == NetworkOperationKind::signal &&
                   polled.completion.signal == &worker->stop_signal &&
                   polled.completion.signal_value == kStopSignalValue) {
            step = dispatch(worker, NetworkWorkerEventKind::stop_requested, polled);
        } else {
            step = dispatch(worker, NetworkWorkerEventKind::completion, polled);
        }
    }

    network_loop_release(&worker->loop);
    return 0;
}

NetworkWorkerResult launch_worker(NetworkWorker* worker, NetworkWorkerHandler handler, void* context,
                                  bool asynchronous) noexcept {
    reset_value<NetworkWorker>(worker);
    worker->handler = handler;
    worker->context = context;
    worker->asynchronous_start = asynchronous;
    worker->ready_event = event_create(true, false);
    if (!worker->ready_event) return failure(NetworkWorkerError::event_create, thread_last_error());
    constexpr u32 kWorkerStackReserve = 256 * 1024;
    u32 thread_error = 0;
    worker->thread = thread_start(network_worker_main, worker, kWorkerStackReserve, &thread_error);
    if (!worker->thread) {
        const u32 native_error = thread_error;
        waitable_close(worker->ready_event);
        reset_value<NetworkWorker>(worker);
        return failure(NetworkWorkerError::thread_create, native_error);
    }
    return success();
}

#endif

} // namespace

// A startup failure before any loop exists is only used by the deferred bootstrap failure path.
void network_worker_detail::publish_startup_failure(NetworkWorker* worker, const NetworkResult& error) noexcept {
    worker->native_error = static_cast<u32>(error.native_error);
    worker->startup_error = NetworkWorkerError::network_initialize;
    event_set(worker->ready_event);
    if (worker->asynchronous_start) {
        NetworkPollResult failed{};
        failed.completion.native_error = error.native_error;
        dispatch(worker, NetworkWorkerEventKind::startup_failed, failed);
    }
}

NetworkWorkerResult network_worker_start_async(NetworkWorker* worker, NetworkWorkerHandler handler,
                                               void* context) noexcept {
    return launch_worker(worker, handler, context, true);
}

NetworkWorkerResult network_worker_startup_status(const NetworkWorker* worker) noexcept {
    if (!worker->thread || !worker->ready_event)
        return failure(NetworkWorkerError::invalid_input, ERROR_INVALID_PARAMETER);
    const u32 ready = wait_one(worker->ready_event, 0);
    if (ready == WAIT_TIMEOUT) return failure(NetworkWorkerError::startup_pending, 0);
    if (ready != WAIT_OBJECT_0) return failure(NetworkWorkerError::event_create, thread_last_error());
    return {worker->native_error, worker->startup_error};
}

NetworkWorkerResult network_worker_start(NetworkWorker* worker, NetworkWorkerHandler handler,
                                         void* context) noexcept {
    const auto launched = launch_worker(worker, handler, context, false);
    if (!launched.ok()) return launched;
    const u32 ready = wait_one(worker->ready_event, 5'000);
    if (ready != WAIT_OBJECT_0) {
        const u32 native_error = ready == WAIT_FAILED ? thread_last_error() : WAIT_TIMEOUT;
#if defined(_WIN32)
        // A shared worker that has not published can still be stopped and drained on the dispatcher.
        if (worker->done_event) {
            static_cast<void>(network_signal_post(&worker->loop, &worker->stop_signal, kStopSignalValue));
            wait_one(worker->done_event, INFINITE);
            waitable_close(worker->done_event);
            waitable_close(worker->ready_event);
            reset_value<NetworkWorker>(worker);
        } else {
            close_worker(worker);
        }
#else
        close_worker(worker);
#endif
        return failure(NetworkWorkerError::startup_timeout, native_error);
    }
    if (worker->startup_error != NetworkWorkerError::none) {
        const NetworkWorkerResult result = failure(worker->startup_error, worker->native_error);
#if defined(_WIN32)
        if (worker->done_event) {
            if (worker_registered(worker)) {
                static_cast<void>(network_signal_post(&worker->loop, &worker->stop_signal, kStopSignalValue));
                wait_one(worker->done_event, INFINITE);
            }
            waitable_close(worker->done_event);
            waitable_close(worker->ready_event);
            reset_value<NetworkWorker>(worker);
        } else {
            close_worker(worker);
        }
#else
        close_worker(worker);
#endif
        return result;
    }
    return success();
}

NetworkWorkerResult network_worker_request_stop(NetworkWorker* worker) noexcept {
    const auto startup = network_worker_startup_status(worker);
    if (!startup.ok()) return startup;
    if (!worker->started) return failure(NetworkWorkerError::invalid_input, ERROR_INVALID_PARAMETER);
    const NetworkResult posted = network_signal_post(&worker->loop, &worker->stop_signal,
                                                     kStopSignalValue);
    return posted.ok() ? success()
                       : failure(NetworkWorkerError::signal, static_cast<u32>(posted.native_error));
}

NetworkWorkerResult network_worker_join(NetworkWorker* worker, u32 timeout_milliseconds) noexcept {
    if (!worker->thread) return failure(NetworkWorkerError::invalid_input, ERROR_INVALID_PARAMETER);
#if defined(_WIN32)
    if (worker->done_event) {
        if (wait_one(worker->done_event, timeout_milliseconds) != WAIT_OBJECT_0)
            return failure(NetworkWorkerError::join_timeout, WAIT_TIMEOUT);
        waitable_close(worker->done_event);
        waitable_close(worker->ready_event);
        reset_value<NetworkWorker>(worker);
        return success();
    }
#endif
    if (!thread_wait(thread_of(worker), timeout_milliseconds))
        return failure(NetworkWorkerError::join_timeout, WAIT_TIMEOUT);
    close_worker(worker);
    return success();
}

} // namespace maicord
