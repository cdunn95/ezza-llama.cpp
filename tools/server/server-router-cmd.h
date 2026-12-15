#pragma once

#include <functional>

// process-wide handler for the router-forced sleep command (CMD_ROUTER_TO_CHILD_SLEEP).
// a child registers it at startup (server_queue::start_loop); server_role::setup()
// calls it from its stdin loop.
void server_set_sleep_command_handler(std::function<void()> handler);

// runs the registered handler, false when none is registered
bool server_run_sleep_command_handler();
