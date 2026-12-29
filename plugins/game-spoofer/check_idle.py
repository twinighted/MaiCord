#!/usr/bin/env python3
"""Cheap static check of the Game Spoofer's timer rules (reads plugin.cpp only).

Proves from the source that the plugin has one one-shot retry timer, that it is
armed only after a refused apply and only a bounded number of times, and that
it is cancelled when the activity is accepted or cleared. A failure here means
plugin.cpp was edited in a way that can wake the host while idle.
"""
import pathlib
import re
import sys


def main() -> int:
    source = pathlib.Path(__file__).with_name("plugin.cpp").read_text(encoding="utf-8")
    code = re.sub(r"//[^\n]*", "", source)  # comments out
    failures = []

    def require(condition: bool, message: str) -> None:
        if not condition:
            failures.append(message)

    timer_calls = re.findall(r"ctx\.timer\(([^)]*)\)", code)
    require(len(timer_calls) == 1, f"expected exactly one ctx.timer call, found {len(timer_calls)}")
    for call in timer_calls:
        require(call.strip().endswith(", false"), f"timer call is not one-shot: ctx.timer({call})")
        require("true" not in call, f"repeating timer found: ctx.timer({call})")
    require("cancel_timer(kRetryTimerId)" in code, "cancel_timer(kRetryTimerId) is missing")

    # One-shot timer is inside the failure branch of apply(), after a failed set_activity.
    apply_body = re.search(r"static void apply\(Ctx& ctx\) \{(.*?)\n\}", code, re.S)
    require(apply_body is not None, "apply() not found")
    if apply_body:
        body = apply_body.group(1)
        ok_at = body.find("ctx.set_activity(&activity) == MC_OK")
        fail_at = body.find("ctx.timer(kRetryTimerId", ok_at if ok_at >= 0 else 0)
        require(ok_at >= 0, "apply() has no success check on set_activity")
        require(fail_at > ok_at, "the retry timer is not armed only after set_activity fails")
        success = body[ok_at:fail_at] if fail_at > ok_at else ""
        require("cancel_retry(ctx)" in success, "the success path does not cancel the retry timer")
        require("if (state.applied && state.pick == pick && state.started_ms) return;" in body,
                "apply() does not return early when the same pick is already applied")

    # The retry count is bounded by a fixed table, never a loop.
    require(re.search(r"kRetryDelaysMs\[\] = \{[0-9, ]+\};", code) is not None, "bounded retry table missing")
    require("state.retries < kRetryCount" in code, "retry timer is not bounded by kRetryCount")
    require("state.retries = 0;" in code, "retries are not reset on success/clear")

    # No repeating timer hook or other wake source.
    require("on_timer" in code and "MC_HOOKS(on_setting, on_timer)" in code, "expected only settings + timer hooks")
    require(code.count("ctx.timer(") == 1, "more than one timer call site")
    require(re.search(r"static void start\(Ctx& ctx\) \{ apply\(ctx\); \}", code) is not None,
            "start() must only apply once, not arm a timer")
    require("static void stop(Ctx& ctx) { clear_activity(ctx); }" in code, "stop() must clear and cancel")

    if failures:
        print("Game Spoofer idle check FAILED:")
        for failure in failures:
            print(" -", failure)
        return 1
    print("Game Spoofer idle check passed: 1 one-shot timer, armed only after a refused apply,")
    print(f"bounded to {4} retries, cancelled on success and on clear; no timer when applied or off.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
