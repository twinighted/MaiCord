#include "../../support/test_check.hpp"
#include "channel_switch_memory.cpp"

MAICORD_TEST_ENTRY(maicord_channel_switch_memory_entry) {
    maicord::test_channel_switch_memory(maicord::check);
    maicord::test_exit(maicord::g_failures, "channel_switch_memory");
}
