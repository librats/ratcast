// Part of every test program (ratcast_add_test()): what the tests log, on
// stderr with GoogleTest's own output around it. Nothing is written until a
// program asks for it, and a test that failed on a CI runner is explained by
// little else.

#include "ratcast/log.h"

namespace {

[[maybe_unused]] const bool logging = [] {
    ratcast::log_to_console(degitx::log::Level::info);
    return true;
}();

}  // namespace
