#include "maicord/platform/net/worker.hpp"
#include "../../../src/platform/net/worker_startup.hpp"
#include "maicord/core/win32_kernel.hpp"
namespace maicord {
namespace {
struct Context {
    HANDLE callback;
    HANDLE release;
    DWORD caller_thread;
    volatile LONG started;
    volatile LONG failed;
    volatile LONG correct_thread;
};
NetworkWorkerStep handler(void* context, NetworkLoop* loop, const NetworkWorkerEvent& event) noexcept {
    auto* c = static_cast<Context*>(context);
    if (event.kind == NetworkWorkerEventKind::started) {
        InterlockedExchange(&c->started, loop && loop->completion_port ? 1 : -1);
        InterlockedExchange(&c->correct_thread, GetCurrentThreadId() != c->caller_thread);
        SetEvent(c->callback);
    } else if (event.kind == NetworkWorkerEventKind::startup_failed) {
        InterlockedExchange(&c->failed, !loop->completion_port && event.poll.completion.native_error == ERROR_NOT_ENOUGH_MEMORY ? 1 : -1);
        InterlockedExchange(&c->correct_thread, GetCurrentThreadId() != c->caller_thread);
        SetEvent(c->callback);
        WaitForSingleObject(c->release, INFINITE);
        return {INFINITE, true};
    } else if (event.kind == NetworkWorkerEventKind::stop_requested) return {INFINITE, true};
    return {INFINITE, false};
}

#if defined(_WIN32)
// Two workers share the one process-wide dispatcher: both handlers run on the same thread, per-worker signals
// keep FIFO order, a per-worker deadline fires only for its own worker, and stopping one worker leaves the other
// running. This is the L2 single-network-thread contract on Windows.
struct SharedFixture;
struct SharedContext {
    SharedFixture* fixture;
    u32 id;
    NetworkSignal first;
    NetworkSignal second;
    volatile LONG completions;
    volatile LONG deadlines;
    volatile LONG stops;
    volatile LONG order[4];
};
struct SharedFixture {
    HANDLE started;
    HANDLE completions;
    HANDLE deadline;
    HANDLE released;
    DWORD caller_thread;
    volatile LONG handler_thread;
    volatile LONG thread_mismatch;
};
NetworkWorkerStep shared_handler(void* context, NetworkLoop* loop, const NetworkWorkerEvent& event) noexcept {
    auto* c = static_cast<SharedContext*>(context);
    auto* f = c->fixture;
    if (event.kind == NetworkWorkerEventKind::started) {
        const DWORD now = GetCurrentThreadId();
        if (InterlockedCompareExchange(&f->handler_thread, static_cast<LONG>(now), 0) == 0) {
            if (now == f->caller_thread) InterlockedExchange(&f->thread_mismatch, 1);
        } else if (static_cast<DWORD>(f->handler_thread) != now) {
            InterlockedExchange(&f->thread_mismatch, 1);
        }
        SetEvent(c->id == 0 ? f->started : f->released);
        return {c->id == 0 ? 30u : INFINITE, false};
    }
    if (event.kind == NetworkWorkerEventKind::completion && event.poll.completion.signal) {
        const LONG index = c->completions;
        if (index < 4) InterlockedExchange(&c->order[index], static_cast<LONG>(event.poll.completion.signal_value));
        InterlockedIncrement(&c->completions);
        if (event.poll.completion.signal == &c->first) {
            static_cast<void>(network_signal_post(loop, &c->second, 2));
        } else if (event.poll.completion.signal == &c->second) {
            if (c->id == 1) SetEvent(f->completions);
        }
        return {INFINITE, false};
    }
    if (event.kind == NetworkWorkerEventKind::deadline) {
        InterlockedIncrement(&c->deadlines);
        if (c->id == 0) {
            SetEvent(f->deadline);
            return {INFINITE, true};
        }
        return {INFINITE, false};
    }
    if (event.kind == NetworkWorkerEventKind::stop_requested) {
        InterlockedIncrement(&c->stops);
        SetEvent(f->completions);
        return {INFINITE, true};
    }
    return {INFINITE, false};
}
void test_shared_network_dispatcher(void (*check)(bool, const char*) noexcept) noexcept {
    SharedFixture fixture{};
    fixture.started = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    fixture.completions = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    fixture.deadline = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    fixture.released = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    fixture.caller_thread = GetCurrentThreadId();
    if (!fixture.started || !fixture.completions || !fixture.deadline || !fixture.released) {
        check(false, "shared dispatcher fixture creates events");
        return;
    }
    SharedContext a{&fixture, 0};
    SharedContext b{&fixture, 1};
    NetworkWorker wa{};
    NetworkWorker wb{};
    const auto started_a = network_worker_start(&wa, shared_handler, &a);
    check(started_a.ok(), "shared dispatcher starts worker A");
    if (!started_a.ok()) return;
    const auto started_b = network_worker_start(&wb, shared_handler, &b);
    check(started_b.ok(), "shared dispatcher starts worker B");
    if (!started_b.ok()) {
        network_worker_request_stop(&wa);
        network_worker_join(&wa, 5000);
        return;
    }
    check(WaitForSingleObject(fixture.started, 5000) == WAIT_OBJECT_0 &&
          WaitForSingleObject(fixture.released, 5000) == WAIT_OBJECT_0,
        "both shared workers publish started");
    check(fixture.handler_thread != 0 && !fixture.thread_mismatch &&
          static_cast<DWORD>(fixture.handler_thread) != fixture.caller_thread,
        "all shared workers run off the caller on one dispatcher thread");
    check(network_signal_post(&wa.loop, &a.first, 1).ok() &&
          network_signal_post(&wb.loop, &b.first, 1).ok(),
        "both shared loops accept signals directly");
    check(WaitForSingleObject(fixture.completions, 5000) == WAIT_OBJECT_0 &&
          a.completions == 2 && b.completions == 2 && a.order[0] == 1 && a.order[1] == 2 &&
          b.order[0] == 1 && b.order[1] == 2,
        "shared dispatcher preserves per-worker FIFO signal order");
    check(WaitForSingleObject(fixture.deadline, 5000) == WAIT_OBJECT_0 && a.deadlines == 1 && b.deadlines == 0,
        "a worker deadline fires only for the waiting worker");
    const u32 old_route = wa.loop.route;
    const HANDLE port = wa.loop.completion_port;
    check(network_worker_join(&wa, 5000).ok() && wb.thread != nullptr,
        "joining an exited shared worker keeps another worker registered");
    // Reuse worker A's route slot with worker C, then feed the dispatcher a completion carrying A's old route
    // token. It must be dropped (no handler call, no dereference of A's reset loop), and B's next signal must still
    // arrive in order.
    SharedContext c{&fixture, 2};
    NetworkWorker wc{};
    const auto started_c = network_worker_start(&wc, shared_handler, &c);
    check(started_c.ok() && old_route != 0 && wc.loop.route != 0 && wc.loop.route != old_route &&
          (wc.loop.route & 127u) == (old_route & 127u),
        "a reused route slot carries a new generation token");
    ResetEvent(fixture.completions);
    b.completions = 0;
    b.deadlines = 0;
    for (u32 i = 0; i < 4; ++i) b.order[i] = 0;
    NetworkSignal stale_signal{};
    NetworkOperation stale_operation{};
    stale_operation.owner = &stale_signal;
    stale_operation.kind = NetworkOperationKind::signal;
    stale_operation.route = old_route;
    stale_signal.value = 99;
    const bool stale_posted = PostQueuedCompletionStatus(
        port, 0, reinterpret_cast<ULONG_PTR>(&stale_signal),
        reinterpret_cast<LPOVERLAPPED>(&stale_operation.overlapped)) != FALSE;
    check(stale_posted && network_signal_post(&wb.loop, &b.first, 3).ok() &&
          WaitForSingleObject(fixture.completions, 5000) == WAIT_OBJECT_0 &&
          b.completions == 2 && b.order[0] == 3 && b.order[1] == 2 &&
          wc.thread != nullptr && c.completions == 0 && c.deadlines == 0 && c.stops == 0,
        "a stale completion from an exited worker or reused slot is dropped");
    check(network_worker_request_stop(&wc).ok() && network_worker_join(&wc, 5000).ok() && c.stops == 1,
        "the worker in the reused route slot stops and joins independently");
    check(network_worker_request_stop(&wb).ok() && network_worker_join(&wb, 5000).ok() && b.stops == 1,
        "remaining shared worker stops and joins independently");
    CloseHandle(fixture.started);
    CloseHandle(fixture.completions);
    CloseHandle(fixture.deadline);
    CloseHandle(fixture.released);
}
#endif

DWORD WINAPI fail_bootstrap(void* context) noexcept {
    auto* worker = static_cast<NetworkWorker*>(context);
    network_worker_detail::publish_startup_failure(worker, {ERROR_NOT_ENOUGH_MEMORY, NetworkError::completion_port_create});
    return 1;
}
}
void test_network_worker_async(void (*check)(bool, const char*) noexcept) noexcept {
    Context context{};
    context.callback = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    context.release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    context.caller_thread = GetCurrentThreadId();
    if (!context.callback || !context.release) {
        check(false, "asynchronous worker fixture creates events");
        if (context.callback) CloseHandle(context.callback);
        if (context.release) CloseHandle(context.release);
        return;
    }
    NetworkWorker worker{};
    check(network_worker_startup_status(&worker).error == NetworkWorkerError::invalid_input,
        "empty worker has no startup publication");
    const auto started = network_worker_start_async(&worker, handler, &context);
    check(started.ok() && worker.thread && worker.ready_event && worker.asynchronous_start,
        "asynchronous worker start transfers live context ownership without waiting");
    if (started.ok()) {
        const auto initial = network_worker_startup_status(&worker);
        check(initial.ok() || initial.error == NetworkWorkerError::startup_pending,
            "asynchronous startup exposes pending or published readiness");
        const bool ready = WaitForSingleObject(worker.ready_event, 5000) == WAIT_OBJECT_0 && network_worker_startup_status(&worker).ok();
        const bool entered = ready && WaitForSingleObject(context.callback, 5000) == WAIT_OBJECT_0;
        check(entered && context.started == 1 && context.correct_thread == 1 &&
            network_worker_join(&worker, 0).error == NetworkWorkerError::join_timeout,
            "started callback runs off caller thread and nonblocking join retains its owner");
        check(ready && network_worker_request_stop(&worker).ok() && network_worker_join(&worker, 5000).ok(),
            "asynchronously started worker stops and drains normally");
    }
    if (!worker.thread) {
        ResetEvent(context.callback); context.correct_thread = 0; context.failed = 0;
        worker.ready_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        worker.handler = handler; worker.context = &context; worker.asynchronous_start = true;
        worker.thread = CreateThread(nullptr, 256 * 1024, fail_bootstrap, &worker, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
        if (worker.thread && worker.ready_event) {
            const bool failed = WaitForSingleObject(worker.ready_event, 5000) == WAIT_OBJECT_0 &&
                WaitForSingleObject(context.callback, 5000) == WAIT_OBJECT_0;
            const auto status = network_worker_startup_status(&worker);
            check(failed && status.error == NetworkWorkerError::network_initialize && status.native_error == ERROR_NOT_ENOUGH_MEMORY &&
                context.failed == 1 && context.correct_thread == 1,
                "deferred bootstrap failure publishes error and final callback on worker thread");
            check(network_worker_request_stop(&worker).error == NetworkWorkerError::network_initialize &&
                network_worker_join(&worker, 0).error == NetworkWorkerError::join_timeout,
                "failed startup never posts into an absent loop or frees a running failure callback");
            SetEvent(context.release);
            check(network_worker_join(&worker, 5000).ok() && !worker.thread && !worker.ready_event,
                "failed asynchronous startup joins and clears every handle");
        } else {
            check(false, "bootstrap failure fixture starts");
            SetEvent(context.release);
            if (worker.thread) network_worker_join(&worker, INFINITE);
            else if (worker.ready_event) CloseHandle(worker.ready_event);
        }
    }
    // Never let a failed assertion release callback-owned fixture storage.
    if (worker.thread) { SetEvent(context.release); network_worker_request_stop(&worker); network_worker_join(&worker, INFINITE); }
    CloseHandle(context.callback); CloseHandle(context.release);
#if defined(_WIN32)
    test_shared_network_dispatcher(check);
#endif
}
}
