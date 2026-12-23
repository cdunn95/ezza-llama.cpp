#pragma once

#include <functional>

// process-wide handler for the router-forced sleep command (CMD_ROUTER_TO_CHILD_SLEEP).
// a child registers it at startup (server_queue constructor); server_role::setup()
// calls it from its stdin loop.
void server_set_sleep_command_handler(std::function<void()> handler);

// runs the registered handler, false when none is registered
bool server_run_sleep_command_handler();

// process-wide handler for the router-forced slot reset (CMD_ROUTER_TO_CHILD_SLOT_RESET),
// same registration pattern as the sleep command
void server_set_slot_reset_command_handler(std::function<void()> handler);

bool server_run_slot_reset_command_handler();

// process-wide handler for the router-forced prompt cache resize
// (CMD_ROUTER_TO_CHILD_KV_RESIZE), same registration pattern as the sleep command;
// the args are the generation and the new limit in MiB
void server_set_kv_resize_command_handler(std::function<void(int64_t, int32_t)> handler);

bool server_run_kv_resize_command_handler(int64_t generation, int32_t limit_mib);
